//! The values in boot sectors that a clone changes: serial numbers of volumes, and the first sector of the partition ("hidden sectors").
use crate::fs::{fat, u16le, u32le, u64le};

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    if let Some(s) = b.get_mut(at..at + v.len()) {
        s.copy_from_slice(v);
    }
}

/// Changes the boot sectors in `head` (the first bytes of a partition) and `tail` (the backup boot sector of NTFS, at the end of the volume).
///
/// `serial`: 8 random bytes for a new serial number, or None to keep it. `moved`: (old, new) first sector of the partition: the value
/// in the boot sector changes only when it agrees with the old place.
pub fn apply(head: &mut [u8], tail: Option<&mut [u8]>, serial: Option<[u8; 8]>, moved: (u64, u64)) {
    if head.len() < 512 {
        return;
    }
    let hidden = |b: &mut [u8]| {
        if u64::from(u32le(b, 0x1C)) == moved.0 {
            put(b, 0x1C, &u32::try_from(moved.1).unwrap_or(u32::MAX).to_le_bytes());
        }
    };
    if &head[3..11] == b"NTFS    " {
        let change = |b: &mut [u8]| {
            if b.len() >= 512 && &b[3..11] == b"NTFS    " {
                hidden(b);
                if let Some(s) = serial {
                    put(b, 0x48, &s);
                }
            }
        };
        change(head);
        if let Some(t) = tail {
            change(t);
        }
    } else if &head[3..11] == b"EXFAT   " {
        exfat(head, serial, moved);
    } else if u16le(head, 510) == 0xAA55 && fat::looks_like(head) {
        let sector = usize::from(u16le(head, 11)).max(512);
        let fat32 = u16le(head, 22) == 0;
        let backup = if fat32 { usize::from(u16le(head, 50)) } else { 0 };
        let change = |b: &mut [u8]| {
            hidden(b);
            if let Some(s) = serial {
                put(b, if fat32 { 67 } else { 39 }, &s[..4]);
            }
        };
        change(head);
        if backup > 0 && backup < 0xFFFF {
            if let Some(b) = head.get_mut(backup * sector..).filter(|b| b.len() >= 512 && u16le(b, 510) == 0xAA55) {
                change(b);
            }
        }
    }
}

/// The serial number of the volume whose first bytes are `head`, in the form that `apply` takes.
pub fn serial(head: &[u8]) -> Option<[u8; 8]> {
    let (at, len) = match head.get(3..11)? {
        b"NTFS    " => (0x48, 8),
        b"EXFAT   " => (100, 4),
        _ if head.len() >= 512 && u16le(head, 510) == 0xAA55 && fat::looks_like(head) => (if u16le(head, 22) == 0 { 67 } else { 39 }, 4),
        _ => return None,
    };
    let mut s = [0; 8];
    s[..len].copy_from_slice(head.get(at..at + len)?);
    Some(s)
}

/// exFAT: both boot regions of 12 sectors. Sector 11 of each one is the checksum of the other eleven.
fn exfat(head: &mut [u8], serial: Option<[u8; 8]>, moved: (u64, u64)) {
    let shift = head.get(108).copied().unwrap_or(0);
    if !(9..=12).contains(&shift) {
        return;
    }
    let sector = 1usize << shift;
    for region in [0, 12 * sector] {
        let Some(r) = head.get_mut(region..region + 12 * sector) else { return };
        if &r[3..11] != b"EXFAT   " {
            continue;
        }
        if moved.0 != 0 && u64le(r, 64) == moved.0 {
            put(r, 64, &moved.1.to_le_bytes());
        }
        if let Some(s) = serial {
            put(r, 100, &s[..4]);
        }
        let sum = exfat_checksum(&r[..11 * sector]);
        for c in r[11 * sector..].chunks_exact_mut(4) {
            c.copy_from_slice(&sum.to_le_bytes());
        }
    }
}

pub fn exfat_checksum(region: &[u8]) -> u32 {
    region.iter().enumerate().filter(|(i, _)| !matches!(i, 106 | 107 | 112)).fold(0u32, |sum, (_, b)| sum.rotate_right(1).wrapping_add(u32::from(*b)))
}
