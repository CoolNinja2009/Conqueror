//! MBR and GPT: the parser, which later stages also use, and the operation `table`.
use serde_json::{json, Value};

use crate::dev::{read_bytes, Dev};
use crate::fs::{u16le, u32le, u64le, utf16};
use crate::job::{Fail, Job};

const MOST_LOGICAL: usize = 128;
/// The sectors of a chain, with those that have no partition.
const MOST_LINKS: usize = 512;
const MOST_ENTRIES: u32 = 1024;

#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct MbrEntry {
    pub boot: u8,
    pub chs_first: [u8; 3],
    pub kind: u8,
    pub chs_last: [u8; 3],
    pub first_lba: u32,
    pub sectors: u32,
}
impl MbrEntry {
    pub fn read(b: &[u8]) -> MbrEntry {
        let three = |at: usize| [b[at], b[at + 1], b[at + 2]];
        MbrEntry { boot: b[0], chs_first: three(1), kind: b[4], chs_last: three(5), first_lba: u32le(b, 8), sectors: u32le(b, 12) }
    }
    pub fn used(&self) -> bool {
        self.kind != 0 && self.sectors != 0
    }
    pub fn extended(&self) -> bool {
        matches!(self.kind, 0x05 | 0x0F | 0x85)
    }
    /// An entry with a type and a place, but without a length in sectors: an old program wrote only the numbers of cylinders, or the entry
    /// is damaged. Nobody can tell where this partition is.
    pub fn odd(&self) -> bool {
        self.kind != 0 && self.sectors == 0 && (self.first_lba != 0 || self.chs_first != [0; 3] || self.chs_last != [0; 3])
    }
}

/// A logical partition of the extended partition.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Logical {
    /// The sector of its EBR.
    pub ebr_lba: u64,
    /// The first sector of the partition on the disk.
    pub first_lba: u64,
    pub entry: MbrEntry,
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Mbr {
    pub disk_signature: u32,
    pub entries: [MbrEntry; 4],
    pub logical: Vec<Logical>,
    /// The sectors of the chain with a signature, also those without a partition.
    pub chain: Vec<u64>,
    /// The chain ends before its last link, or it has entries that this program does not use: more logical partitions can be there.
    pub broken: bool,
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct GptHeader {
    pub revision: u32,
    pub header_size: u32,
    pub header_crc: u32,
    pub my_lba: u64,
    pub alternate_lba: u64,
    pub first_usable: u64,
    pub last_usable: u64,
    pub disk_guid: [u8; 16],
    pub entries_lba: u64,
    pub entry_count: u32,
    pub entry_size: u32,
    pub entries_crc: u32,
}

#[derive(Debug, Clone, PartialEq)]
pub struct GptEntry {
    /// The number of the entry, from 1.
    pub n: u32,
    pub type_guid: [u8; 16],
    pub guid: [u8; 16],
    pub first_lba: u64,
    pub last_lba: u64,
    pub attributes: u64,
    pub name: String,
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Gpt {
    pub header: GptHeader,
    /// Only the entries that are in use.
    pub entries: Vec<GptEntry>,
    pub header_ok: bool,
    pub entries_ok: bool,
}
impl Gpt {
    pub fn ok(&self) -> bool {
        self.header_ok && self.entries_ok
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Style {
    #[default]
    None,
    Mbr,
    Gpt,
}
impl Style {
    pub fn name(self) -> &'static str {
        match self {
            Style::None => "none",
            Style::Mbr => "mbr",
            Style::Gpt => "gpt",
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct Table {
    pub style: Style,
    pub mbr: Option<Mbr>,
    /// The GPT at sector 1. None: sector 1 has no GPT signature.
    pub main: Option<Gpt>,
    /// The copy at the end of the disk.
    pub copy: Option<Gpt>,
}

/// A partition of the table, in bytes.
#[derive(Debug, Clone, PartialEq)]
pub struct Partition {
    pub n: u32,
    pub start: u64,
    pub length: u64,
    pub mbr_type: Option<u8>,
    pub type_guid: Option<[u8; 16]>,
    pub name: String,
}

pub fn crc32(data: &[u8]) -> u32 {
    let mut table = [0u32; 256];
    for (i, t) in table.iter_mut().enumerate() {
        *t = (0..8).fold(i as u32, |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 });
    }
    !data.iter().fold(!0u32, |c, b| table[usize::from((c as u8) ^ b)] ^ (c >> 8))
}

/// The usual text form of a GUID on disk.
pub fn guid_text(g: &[u8; 16]) -> String {
    let tail: String = g[10..].iter().map(|b| format!("{b:02x}")).collect();
    format!("{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{tail}", u32le(g, 0), u16le(g, 4), u16le(g, 6), g[8], g[9])
}

const GUIDS: &[(&str, &str)] = &[
    ("c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "EFI system"),
    ("21686148-6449-6e6f-744e-656564454649", "BIOS boot"),
    ("024dee41-33e7-11d3-9d69-0008c781f39f", "MBR partition scheme"),
    ("e3c9e316-0b5c-4db8-817d-f92df00215ae", "Microsoft reserved"),
    ("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "Basic data"),
    ("de94bba4-06d1-4d40-a16a-bfd50179d6ac", "Windows recovery"),
    ("5808c8aa-7e8f-42e0-85d2-e1e90434cfb3", "Windows dynamic disk metadata"),
    ("af9b60a0-1431-4f62-bc68-3311714a69ad", "Windows dynamic disk data"),
    ("e75caf8f-f680-4cee-afa3-b001e56efc2d", "Storage Spaces"),
    ("558d43c5-a1ac-43c0-aac8-d1472b2923d1", "Storage Replica"),
    ("0fc63daf-8483-4772-8e79-3d69d8477de4", "Linux file system"),
    ("0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "Linux swap"),
    ("e6d6d379-f507-44c2-a23c-238f2a3df928", "Linux LVM"),
    ("a19d880f-05fc-4d3b-a006-743f0f84911e", "Linux RAID"),
    ("ca7d7ccb-63ed-4c53-861c-1742536059cc", "Linux LUKS"),
    ("7ffec5c9-2d00-49b7-8941-3ea10a5586b7", "Linux plain encryption"),
    ("933ac7e1-2eb4-4f13-b844-0e14e2aef915", "Linux home"),
    ("4f68bce3-e8cd-4db1-96e7-fbcaf984b709", "Linux root (x86-64)"),
    ("b921b045-1df0-41c3-af44-4c6f280d3fae", "Linux root (ARM64)"),
    ("bc13c2ff-59e6-4262-a352-b275fd6f7172", "Linux extended boot"),
    ("48465300-0000-11aa-aa11-00306543ecac", "Apple HFS+"),
    ("7c3457ef-0000-11aa-aa11-00306543ecac", "Apple APFS"),
    ("426f6f74-0000-11aa-aa11-00306543ecac", "Apple boot"),
    ("6a898cc3-1dd2-11b2-99a6-080020736631", "ZFS"),
    ("516e7cb6-6ecf-11d6-8ff8-00022d09712b", "FreeBSD UFS"),
    ("83bd6b9d-7f41-11dc-be0b-001560b84f0f", "FreeBSD boot"),
    ("fe3a2a5d-4f32-41a7-b725-accc3285a309", "ChromeOS kernel"),
    ("aa31e02a-400f-11db-9590-000c2911d1b8", "VMware VMFS"),
];

const TYPES: &[(u8, &str)] = &[
    (0x01, "FAT12"),
    (0x04, "FAT16 (small)"),
    (0x05, "Extended"),
    (0x06, "FAT16"),
    (0x07, "NTFS or exFAT"),
    (0x0B, "FAT32"),
    (0x0C, "FAT32 (LBA)"),
    (0x0E, "FAT16 (LBA)"),
    (0x0F, "Extended (LBA)"),
    (0x11, "Hidden FAT12"),
    (0x17, "Hidden NTFS or exFAT"),
    (0x1B, "Hidden FAT32"),
    (0x1C, "Hidden FAT32 (LBA)"),
    (0x27, "Windows recovery"),
    (0x42, "Windows dynamic disk"),
    (0x82, "Linux swap"),
    (0x83, "Linux"),
    (0x85, "Linux extended"),
    (0x8E, "Linux LVM"),
    (0xA5, "FreeBSD"),
    (0xA6, "OpenBSD"),
    (0xAF, "Apple HFS+"),
    (0xBE, "Solaris boot"),
    (0xBF, "Solaris"),
    (0xEB, "BeOS"),
    (0xEE, "GPT protective"),
    (0xEF, "EFI system"),
    (0xFB, "VMware VMFS"),
    (0xFD, "Linux RAID"),
];

pub fn guid_name(g: &[u8; 16]) -> &'static str {
    let text = guid_text(g);
    GUIDS.iter().find(|(k, _)| *k == text).map_or("Unknown type", |(_, n)| n)
}
pub fn mbr_type_name(t: u8) -> &'static str {
    TYPES.iter().find(|(k, _)| *k == t).map_or("Unknown type", |(_, n)| n)
}

fn sector_at(dev: &dyn Dev, lba: u64) -> Option<Vec<u8>> {
    let sector = u64::from(dev.sector());
    read_bytes(dev, lba.checked_mul(sector)?, sector as usize).ok()
}

/// The chain of an extended partition: its logical partitions, each sector that the reader visits, and what is wrong with it.
#[derive(Debug, Clone, Default)]
pub struct Chain {
    pub logical: Vec<Logical>,
    /// Also the sectors of the chain that have no partition, and a last one that is not good.
    pub sectors: Vec<u64>,
    /// How many of them have a signature.
    pub signed: usize,
    /// The chain ends before its last link, or it has entries that this program does not use.
    pub damaged: bool,
}

/// Follows the chain of the extended partition `ext`.
pub fn chain(dev: &dyn Dev, ext: MbrEntry) -> Chain {
    let base = u64::from(ext.first_lba);
    let mut c = Chain::default();
    let mut at = base;
    while c.logical.len() < MOST_LOGICAL && c.sectors.len() < MOST_LINKS && !c.sectors.contains(&at) {
        c.sectors.push(at);
        // a sector that nobody can read is not an empty one
        let Some(b) = sector_at(dev, at).filter(|b| b.len() >= 512) else {
            c.damaged = true;
            return c;
        };
        if u16le(&b, 510) != 0xAA55 {
            // an extended partition without partitions can have no sector of its chain yet
            c.damaged |= at != base;
            return c;
        }
        c.signed += 1;
        let entry = MbrEntry::read(&b[446..462]);
        if entry.used() && !entry.extended() {
            c.logical.push(Logical { ebr_lba: at, first_lba: at + u64::from(entry.first_lba), entry });
        }
        let link = MbrEntry::read(&b[462..478]);
        c.damaged |= entry.used() && entry.extended() || link.used() && !link.extended() || entry.odd() || !link.extended() && link.odd() || b[478..510].iter().any(|x| *x != 0);
        if !link.extended() || link.first_lba == 0 {
            return c;
        }
        at = base + u64::from(link.first_lba);
    }
    // a circle, or too many
    c.damaged = true;
    c
}

/// The GPT whose header is at `lba`. None: that sector has no GPT signature.
pub fn read_gpt(dev: &dyn Dev, lba: u64) -> Option<Gpt> {
    let b = sector_at(dev, lba)?;
    if b.get(..8) != Some(b"EFI PART") {
        return None;
    }
    let header = GptHeader {
        revision: u32le(&b, 8),
        header_size: u32le(&b, 12),
        header_crc: u32le(&b, 16),
        my_lba: u64le(&b, 24),
        alternate_lba: u64le(&b, 32),
        first_usable: u64le(&b, 40),
        last_usable: u64le(&b, 48),
        disk_guid: b[56..72].try_into().unwrap_or_default(),
        entries_lba: u64le(&b, 72),
        entry_count: u32le(&b, 80),
        entry_size: u32le(&b, 84),
        entries_crc: u32le(&b, 88),
    };
    let size = header.header_size as usize;
    let header_ok = (92..=b.len()).contains(&size) && header.my_lba == lba && {
        let mut copy = b[..size].to_vec();
        copy[16..20].fill(0);
        crc32(&copy) == header.header_crc
    };
    let mut gpt = Gpt { header, header_ok, ..Default::default() };
    let h = &gpt.header;
    if !(128..=4096).contains(&h.entry_size) || !h.entry_size.is_power_of_two() || h.entry_count > MOST_ENTRIES {
        return Some(gpt);
    }
    let len = h.entry_count as usize * h.entry_size as usize;
    let Some(data) = h.entries_lba.checked_mul(u64::from(dev.sector())).and_then(|at| read_bytes(dev, at, len).ok()) else { return Some(gpt) };
    gpt.entries_ok = crc32(&data) == h.entries_crc;
    for (i, e) in data.chunks_exact(h.entry_size as usize).enumerate() {
        let type_guid: [u8; 16] = e[..16].try_into().unwrap_or_default();
        if type_guid == [0; 16] {
            continue;
        }
        let name = utf16(&e[56..128]);
        gpt.entries.push(GptEntry {
            n: i as u32 + 1,
            type_guid,
            guid: e[16..32].try_into().unwrap_or_default(),
            first_lba: u64le(e, 32),
            last_lba: u64le(e, 40),
            attributes: u64le(e, 48),
            name: name.split('\0').next().unwrap_or_default().to_string(),
        });
    }
    Some(gpt)
}

pub fn read(dev: &dyn Dev) -> Table {
    let mut t = Table::default();
    let sectors = dev.size() / u64::from(dev.sector().max(1));
    let zero = sector_at(dev, 0);
    let mut volume = false;
    if let Some(b) = zero.as_deref().filter(|b| b.len() >= 512 && u16le(b, 510) == 0xAA55) {
        let mut m = Mbr { disk_signature: u32le(b, 440), ..Default::default() };
        for i in 0..4 {
            m.entries[i] = MbrEntry::read(&b[446 + i * 16..462 + i * 16]);
        }
        // the boot sector of a file system also ends with 55 AA: its "entries" have other boot bytes
        volume = matches!(b.get(3..11), Some(b"NTFS    " | b"EXFAT   ")) || crate::fs::fat::looks_like(b);
        let plausible = m.entries.iter().all(|e| e.boot == 0 || e.boot == 0x80) && !volume;
        if plausible && m.entries.iter().any(MbrEntry::used) {
            if let Some(e) = m.entries.iter().find(|e| e.used() && e.extended()) {
                let c = chain(dev, *e);
                m.chain = c.sectors[..c.signed].to_vec();
                (m.logical, m.broken) = (c.logical, c.damaged);
            }
            t.style = Style::Mbr;
            t.mbr = Some(m);
        }
    }
    t.main = read_gpt(dev, 1);
    let last = sectors.saturating_sub(1);
    // the copy is at the last sector, or where the main header says (a disk that became larger)
    t.copy = read_gpt(dev, last).or_else(|| {
        let other = t.main.as_ref().filter(|g| g.header_ok).map(|g| g.header.alternate_lba)?;
        (other > 1 && other < last).then(|| read_gpt(dev, other)).flatten()
    });
    let protective = t.mbr.as_ref().is_none_or(|m| m.entries.iter().any(|e| e.kind == 0xEE));
    // an old copy at the end of a disk with a new MBR, or with one file system from sector 0, does not make it a GPT disk
    if protective && (t.main.is_some() || t.copy.is_some() && !volume) {
        t.style = Style::Gpt;
    }
    t
}

impl Table {
    /// The GPT to use: the main one, or the copy when the main one is bad.
    pub fn gpt(&self) -> Option<&Gpt> {
        [&self.main, &self.copy].into_iter().flatten().find(|g| g.ok()).or(self.main.as_ref()).or(self.copy.as_ref())
    }

    /// The partitions that are on the device. An extended partition is not in the list: its logical partitions are.
    pub fn partitions(&self, dev: &dyn Dev) -> Vec<Partition> {
        let sector = u64::from(dev.sector());
        let size = dev.size();
        let make = |n: u32, first: u64, count: u64| {
            let start = first.checked_mul(sector).filter(|s| *s < size)?;
            let length = count.checked_mul(sector)?.min(size - start);
            (length > 0).then_some(Partition { n, start, length, mbr_type: None, type_guid: None, name: String::new() })
        };
        let mut list = Vec::new();
        match self.style {
            Style::Gpt => {
                for e in self.gpt().map(|g| g.entries.as_slice()).unwrap_or_default() {
                    let count = e.last_lba.checked_sub(e.first_lba).map_or(0, |n| n.saturating_add(1));
                    if let Some(mut p) = make(e.n, e.first_lba, count) {
                        (p.type_guid, p.name) = (Some(e.type_guid), e.name.clone());
                        list.push(p);
                    }
                }
            }
            Style::Mbr => {
                let Some(m) = &self.mbr else { return list };
                for (i, e) in m.entries.iter().enumerate().filter(|(_, e)| e.used() && !e.extended()) {
                    if let Some(mut p) = make(i as u32 + 1, u64::from(e.first_lba), u64::from(e.sectors)) {
                        p.mbr_type = Some(e.kind);
                        list.push(p);
                    }
                }
                for (i, l) in m.logical.iter().enumerate() {
                    if let Some(mut p) = make(i as u32 + 5, l.first_lba, u64::from(l.entry.sectors)) {
                        p.mbr_type = Some(l.entry.kind);
                        list.push(p);
                    }
                }
            }
            Style::None => {}
        }
        list
    }

    /// The places of the table itself on the disk, as (offset, length) in bytes.
    pub fn areas(&self, dev: &dyn Dev) -> Vec<(u64, u64)> {
        let sector = u64::from(dev.sector());
        let mut list = Vec::new();
        let mut add = |lba: u64, count: u64| {
            if let (Some(a), Some(n)) = (lba.checked_mul(sector), count.checked_mul(sector)) {
                list.push((a, n));
            }
        };
        if self.style != Style::None {
            add(0, 1);
        }
        for at in self.mbr.iter().flat_map(|m| &m.chain) {
            add(*at, 1);
        }
        for g in [&self.main, &self.copy].into_iter().flatten().filter(|_| self.style == Style::Gpt) {
            let h = &g.header;
            add(h.my_lba, 1);
            if h.entry_count <= MOST_ENTRIES && h.entry_size <= 4096 {
                add(h.entries_lba, (u64::from(h.entry_count) * u64::from(h.entry_size)).div_ceil(sector));
            }
        }
        list
    }

    /// The differences between the main GPT and its copy, in plain English.
    pub fn differences(&self, dev: &dyn Dev) -> Vec<String> {
        let mut out = Vec::new();
        if self.style != Style::Gpt {
            return out;
        }
        for (g, what) in [(&self.main, "main GPT"), (&self.copy, "copy of the GPT")] {
            match g {
                None => out.push(format!("The {what} is missing.")),
                Some(g) if !g.header_ok => out.push(format!("The header of the {what} is damaged.")),
                Some(g) if !g.entries_ok => out.push(format!("The entries of the {what} are damaged.")),
                Some(_) => {}
            }
        }
        let (Some(a), Some(b)) = (&self.main, &self.copy) else { return out };
        let (x, y) = (&a.header, &b.header);
        let last = (dev.size() / u64::from(dev.sector())).saturating_sub(1);
        if y.my_lba != last {
            out.push("The copy is not at the end of the disk.".into());
        }
        if x.alternate_lba != y.my_lba || y.alternate_lba != x.my_lba {
            out.push("The two headers do not point to each other.".into());
        }
        for (same, what) in [
            (x.disk_guid == y.disk_guid, "disk ID"),
            (x.first_usable == y.first_usable, "first usable sector"),
            (x.last_usable == y.last_usable, "last usable sector"),
            (x.entry_count == y.entry_count, "number of entries"),
            (x.entry_size == y.entry_size, "size of an entry"),
        ] {
            if !same {
                out.push(format!("The {what} is different."));
            }
        }
        let mut numbers: Vec<u32> = a.entries.iter().chain(&b.entries).map(|e| e.n).collect();
        numbers.sort_unstable();
        numbers.dedup();
        for n in numbers {
            let find = |g: &'_ Gpt| g.entries.iter().find(|e| e.n == n).cloned();
            match (find(a), find(b)) {
                (Some(_), None) => out.push(format!("Entry {n} is only in the main GPT.")),
                (None, Some(_)) => out.push(format!("Entry {n} is only in the copy.")),
                (Some(p), Some(q)) if p != q => out.push(format!("Entry {n} is different.")),
                _ => {}
            }
            if out.len() >= 100 {
                break;
            }
        }
        out
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|c| format!("{c:02x}")).collect::<Vec<_>>().join(" ")
}

fn field(job: &Job, area: &str, name: &str, value: String, offset: u64, length: u64) {
    job.row(json!({"area": area, "name": name, "value": value, "offset": offset, "length": length}));
}

fn mbr_fields(job: &Job, b: &[u8]) {
    field(job, "mbr", "Boot code", format!("{} bytes", 440), 0, 440);
    field(job, "mbr", "Disk signature", format!("{:08x}", u32le(b, 440)), 440, 4);
    field(job, "mbr", "Reserved", format!("0x{:04x}", u16le(b, 444)), 444, 2);
    for i in 0..4usize {
        let at = 446 + i * 16;
        let e = MbrEntry::read(&b[at..at + 16]);
        let n = i + 1;
        let at = at as u64;
        field(job, "mbr", &format!("Entry {n} boot flag"), format!("0x{:02x}", e.boot), at, 1);
        field(job, "mbr", &format!("Entry {n} first CHS"), hex(&e.chs_first), at + 1, 3);
        field(job, "mbr", &format!("Entry {n} type"), format!("0x{:02x} {}", e.kind, if e.kind == 0 { "Empty" } else { mbr_type_name(e.kind) }), at + 4, 1);
        field(job, "mbr", &format!("Entry {n} last CHS"), hex(&e.chs_last), at + 5, 3);
        field(job, "mbr", &format!("Entry {n} first sector"), e.first_lba.to_string(), at + 8, 4);
        field(job, "mbr", &format!("Entry {n} sectors"), e.sectors.to_string(), at + 12, 4);
    }
    field(job, "mbr", "Signature", format!("0x{:04x}", u16le(b, 510)), 510, 2);
}

fn gpt_fields(job: &Job, area: &str, g: &Gpt, at: u64) {
    let h = &g.header;
    let crc = |ok: bool, v: u32| format!("0x{v:08x} ({})", if ok { "correct" } else { "wrong" });
    let f = |name: &str, value: String, offset: u64, length: u64| field(job, area, name, value, at + offset, length);
    f("Signature", "EFI PART".into(), 0, 8);
    f("Revision", format!("{}.{}", h.revision >> 16, h.revision & 0xFFFF), 8, 4);
    f("Header size", h.header_size.to_string(), 12, 4);
    f("Header CRC", crc(g.header_ok, h.header_crc), 16, 4);
    f("This header's sector", h.my_lba.to_string(), 24, 8);
    f("Other header's sector", h.alternate_lba.to_string(), 32, 8);
    f("First usable sector", h.first_usable.to_string(), 40, 8);
    f("Last usable sector", h.last_usable.to_string(), 48, 8);
    f("Disk ID", guid_text(&h.disk_guid), 56, 16);
    f("Entries start sector", h.entries_lba.to_string(), 72, 8);
    f("Number of entries", h.entry_count.to_string(), 80, 4);
    f("Size of an entry", h.entry_size.to_string(), 84, 4);
    f("Entries CRC", crc(g.entries_ok, h.entries_crc), 88, 4);
}

/// A saved table goes in one line of the answer. A usual GPT needs 35 KB for all its areas.
const MOST_SAVED: u64 = 256 << 10;

/// The ranges of a disk that describe its table: sector 0, sector 1, the last sector and each place of the table.
pub fn areas(dev: &dyn Dev) -> Vec<(u64, u64)> {
    let sector = u64::from(dev.sector().max(1));
    let size = dev.size() / sector * sector;
    let mut list = read(dev).areas(dev);
    list.extend([(0, sector), (sector, sector), (size.saturating_sub(sector), sector)]);
    list.retain(|(at, len)| *len > 0 && *len <= 8 << 20 && at.checked_add(*len).is_some_and(|e| e <= size));
    list.sort_unstable();
    list.dedup();
    list
}

/// The saved form of the table of a disk.
pub fn save(dev: &dyn Dev) -> Result<Value, Fail> {
    let mut list = Vec::new();
    for (at, len) in areas(dev) {
        list.push(json!({"offset": at, "data": crate::image::hex(&read_bytes(dev, at, len as usize)?)}));
    }
    Ok(json!({"v": 1, "sector": dev.sector(), "size": dev.size(), "areas": list}))
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&["save"])?;
    let dev = job.open()?;
    let sector = u64::from(dev.sector());
    // a read error of sector 0 is an error of the read, not "no table"
    let zero = read_bytes(&*dev, 0, sector as usize)?;
    let t = read(&*dev);
    job.alive()?;
    if t.style != Style::None && zero.len() >= 512 && u16le(&zero, 510) == 0xAA55 {
        mbr_fields(job, &zero);
    }
    let row = |n: u32, kind: String, name: &str, guid: Value, first: u64, last: u64, flags: String, label: &str| {
        job.row(json!({"area": "entry", "n": n, "type": kind, "type_name": name, "guid": guid, "first": first, "last": last, "flags": flags, "name": label}));
    };
    match t.style {
        Style::Gpt => {
            for (area, g) in [("gpt", &t.main), ("gpt_copy", &t.copy)] {
                if let Some(g) = g {
                    gpt_fields(job, area, g, g.header.my_lba.saturating_mul(sector));
                }
            }
            for e in t.gpt().map(|g| g.entries.as_slice()).unwrap_or_default() {
                job.alive()?;
                let guid = json!(guid_text(&e.guid));
                row(e.n, guid_text(&e.type_guid), guid_name(&e.type_guid), guid, e.first_lba, e.last_lba, format!("0x{:016x}", e.attributes), &e.name);
            }
        }
        Style::Mbr => {
            let m = t.mbr.clone().unwrap_or_default();
            let primary = m.entries.iter().enumerate().filter(|(_, e)| e.used()).map(|(i, e)| (i as u32 + 1, u64::from(e.first_lba), *e));
            let logical = m.logical.iter().enumerate().map(|(i, l)| (i as u32 + 5, l.first_lba, l.entry));
            for (n, first, e) in primary.chain(logical) {
                let last = first + u64::from(e.sectors) - 1;
                row(n, format!("0x{:02x}", e.kind), mbr_type_name(e.kind), Value::Null, first, last, format!("0x{:02x}", e.boot), "");
            }
        }
        Style::None => {}
    }
    let state = |g: &Option<Gpt>| match g {
        _ if t.style != Style::Gpt => "none",
        None => "none",
        Some(g) if g.ok() => "ok",
        Some(_) => "bad",
    };
    let main = if t.style == Style::Mbr { "ok" } else { state(&t.main) };
    let mut done = json!({"style": t.style.name(), "main": main, "copy": state(&t.copy), "differences": t.differences(&*dev)});
    // the saved form is a text, so the caller can write it to a file as it is
    if job.args.get("save") == Some(&json!(true)) && t.style != Style::None && areas(&*dev).iter().map(|a| a.1).sum::<u64>() <= MOST_SAVED {
        done["saved"] = json!(save(&*dev)?.to_string());
    }
    Ok(done)
}
