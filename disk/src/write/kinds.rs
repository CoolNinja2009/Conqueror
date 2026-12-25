//! The type of a partition that gets the content of another one. Windows does not show NTFS in a partition of a Linux type, and it offers
//! to format a Linux file system in a partition of its own type. So a type that does not fit the new file system changes, and nothing
//! else of the entry does: its place, its ID and its name stay.
use super::plan::{old_entry, old_mbr_entry, NewTable};
use super::tables::Entry;
use crate::dev::{read_bytes, Dev};
use crate::fs::Kind;
use crate::table::{guid_text, Style, Table};

pub const BASIC: [u8; 16] = [0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7];
pub const EFI: [u8; 16] = [0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B];
const LINUX: [u8; 16] = [0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4];

/// The type and the attributes in a GPT for a type of an MBR. None: this program does not know its GUID.
pub fn to_gpt(mbr: u8) -> Option<([u8; 16], u64)> {
    // no letter, and hidden
    const HIDDEN: u64 = 3 << 62;
    let guid = |text: &str| super::change::guid_of(text).unwrap_or_default();
    Some(match mbr {
        0x01 | 0x04 | 0x06 | 0x07 | 0x0B | 0x0C | 0x0E => (BASIC, 0),
        0x11 | 0x14 | 0x16 | 0x17 | 0x1B | 0x1C | 0x1E => (BASIC, HIDDEN),
        0x27 => (guid("de94bba4-06d1-4d40-a16a-bfd50179d6ac"), 1 << 63 | 1),
        0x82 => (guid("0657fd6d-a4ab-43c4-84e5-0933c84b4f4f"), 0),
        0x83 => (LINUX, 0),
        0x8E => (guid("e6d6d379-f507-44c2-a23c-238f2a3df928"), 0),
        0xEF => (EFI, 0),
        0xFD => (guid("a19d880f-05fc-4d3b-a006-743f0f84911e"), 0),
        _ => return None,
    })
}

/// Gives the entry of an MBR the type of a GPT for its content. False: the program does not know the type.
pub fn change_style(e: &mut Entry, kind: Option<Kind>) -> bool {
    let Some((guid, attributes)) = to_gpt(e.mbr_type) else { return false };
    (e.type_guid, e.attributes, e.mbr_type, e.boot) = (guid, attributes, 0, 0);
    settle(Style::Gpt, e, None, kind);
    true
}

/// The type of an MBR for a FAT partition that became FAT32.
pub fn fat32(mbr: u8) -> u8 {
    match mbr {
        0x01 | 0x04 | 0x06 | 0x0E => 0x0C,
        0x11 | 0x14 | 0x16 | 0x1E => 0x1C,
        t => t,
    }
}

/// What a type is for: 'w' Windows files, 'f' FAT, 'e' EFI, 'r' recovery, 'n' no file system, 'l' Linux or not known.
fn use_of(style: Style, e: &Entry) -> char {
    if style == Style::Gpt {
        return match guid_text(&e.type_guid).as_str() {
            "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7" => 'w',
            "c12a7328-f81f-11d2-ba4b-00a0c93ec93b" => 'e',
            "de94bba4-06d1-4d40-a16a-bfd50179d6ac" => 'r',
            // reserved by Microsoft, BIOS boot
            "e3c9e316-0b5c-4db8-817d-f92df00215ae" | "21686148-6449-6e6f-744e-656564454649" => 'n',
            _ => 'l',
        };
    }
    match e.mbr_type {
        0x01 | 0x04 | 0x06 | 0x0B | 0x0C | 0x0E | 0x11 | 0x14 | 0x16 | 0x1B | 0x1C | 0x1E => 'f',
        0x07 | 0x17 => 'w',
        0x27 => 'r',
        0xEF => 'e',
        _ => 'l',
    }
}

fn fits(style: Style, e: &Entry, kind: Kind) -> bool {
    let fat = matches!(kind, Kind::Fat12 | Kind::Fat16 | Kind::Fat32);
    match use_of(style, e) {
        'w' => !linux(kind) && (style == Style::Gpt || !fat),
        'f' | 'e' => fat,
        'r' => !linux(kind),
        'l' => linux(kind),
        _ => false,
    }
}
fn linux(kind: Kind) -> bool {
    matches!(kind, Kind::Ext2 | Kind::Ext3 | Kind::Ext4)
}

/// Gives the entry a type for this file system. `from`: the entry of the source, when its table is of the same style. True: it changed.
fn settle(style: Style, e: &mut Entry, from: Option<&Entry>, kind: Option<Kind>) -> bool {
    let old = (e.type_guid, e.mbr_type);
    match (kind, from) {
        // the source has the same type for this content: a copy does not know better
        (_, Some(f)) if (f.type_guid, f.mbr_type) == old => {}
        (Some(k), _) if fits(style, e, k) => {}
        (Some(k), Some(f)) if fits(style, f, k) => (e.type_guid, e.mbr_type, e.attributes) = (f.type_guid, f.mbr_type, f.attributes),
        (Some(k), _) => {
            e.type_guid = if linux(k) { LINUX } else { BASIC };
            e.mbr_type = match k {
                Kind::Fat12 => 0x01,
                Kind::Fat16 => 0x0E,
                Kind::Fat32 => 0x0C,
                _ if linux(k) => 0x83,
                _ => 0x07,
            };
            e.attributes = 0;
        }
        // a content that the program does not read (BitLocker, LUKS, Btrfs): the source knows what it is
        (None, Some(f)) => (e.type_guid, e.mbr_type, e.attributes) = (f.type_guid, f.mbr_type, f.attributes),
        (None, None) => {}
    }
    old != (e.type_guid, e.mbr_type)
}

/// Corrects the type of the partition `number` in the new table. A table that stays as it is changes only when the type does not fit.
/// `fixed`: the writer can't write the GPT of this disk without other changes. Then the answer is false, and the type stays.
pub fn correct(table: &mut NewTable, now: &Table, target: &dyn Dev, number: u32, from: Option<&Entry>, kind: Option<Kind>, fixed: bool) -> bool {
    let sector = u64::from(target.sector());
    match table {
        NewTable::Gpt { entries, .. } | NewTable::Mbr { entries, .. } => {
            if let Some(e) = entries.iter_mut().find(|e| e.n == number) {
                settle(now.style, e, from, kind);
            }
            return true;
        }
        NewTable::None => return true,
        NewTable::Keep => {}
    }
    if let Some(g) = now.gpt().filter(|_| now.style == Style::Gpt) {
        let h = &g.header;
        let mut entries: Vec<Entry> = g.entries.iter().map(|e| old_entry(e, sector)).collect();
        if !entries.iter_mut().find(|e| e.n == number).is_some_and(|e| settle(Style::Gpt, e, from, kind)) {
            return true;
        }
        if fixed {
            return false;
        }
        *table = NewTable::Gpt { count: h.entry_count, size: h.entry_size, disk_guid: h.disk_guid, entries, boot_code: Vec::new(), change: Some((h.first_usable, h.last_usable)) };
        return true;
    }
    let Some(m) = &now.mbr else { return true };
    let mut entries: Vec<Entry> = m.entries.iter().enumerate().filter(|(_, e)| e.used()).map(|(i, e)| old_mbr_entry(i as u32 + 1, e, sector)).collect();
    let mut ebrs = Vec::new();
    if number <= 4 {
        if !entries.iter_mut().find(|e| e.n == number).is_some_and(|e| settle(Style::Mbr, e, from, kind)) {
            return true;
        }
    } else {
        let Some(l) = m.logical.get(number as usize - 5) else { return true };
        let mut e = Entry { n: number, mbr_type: l.entry.kind, ..Default::default() };
        if !settle(Style::Mbr, &mut e, from, kind) {
            return true;
        }
        let at = l.ebr_lba * sector;
        let Ok(mut b) = read_bytes(target, at, sector as usize) else { return false };
        b[446 + 4] = e.mbr_type;
        ebrs.push((at, b));
    }
    let Ok(boot_code) = read_bytes(target, 0, 440) else { return false };
    *table = NewTable::Mbr { signature: m.disk_signature, boot_code, entries, ebrs, change: true };
    true
}
