//! The places of the keys of an encrypted volume: the three FVE metadata blocks of BitLocker, and the headers and key slots of LUKS1 and
//! LUKS2. All functions only read. A structure that is not fully understood gives an error, because a key that stays opens the volume.
//!
//! The values come from the public descriptions of the formats: the LUKS1 and LUKS2 on-disk format specifications, and the
//! documentation of libbde and dislocker for BitLocker.
use serde_json::Value;
use sha2::{Digest, Sha256, Sha512};

use crate::dev::{read_bytes, Dev};

/// More than each known header takes. A larger value comes from a damaged header.
const MOST: u64 = 1 << 30;
const FVE: &[u8] = b"-FVE-FS-";
const FVE_BLOCK: u64 = 65536;
/// 4967d63b-2e29-4ad8-8399-f6a339e3d001 as the disk has it.
const FVE_GUID: [u8; 16] = [0x3b, 0xd6, 0x67, 0x49, 0x29, 0x2e, 0xd8, 0x4a, 0x83, 0x99, 0xf6, 0xa3, 0x39, 0xe3, 0xd0, 0x01];
/// The sizes that a LUKS2 header can have: the copy starts right after it.
const LUKS2_SIZES: [u64; 9] = [0x4000, 0x8000, 0x10000, 0x20000, 0x40000, 0x80000, 0x10_0000, 0x20_0000, 0x40_0000];

#[derive(Debug, Clone, PartialEq)]
pub struct Key {
    pub text: &'static str,
    /// The ranges (offset in the volume, length) in the order of the work. The last one tells where the others are, so a second run is
    /// possible after a loss of power.
    pub ranges: Vec<(u64, u64)>,
}

fn u16le(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 2).map_or(0, |v| u64::from(v[0]) | u64::from(v[1]) << 8)
}
fn u64le(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 8).and_then(|v| v.try_into().ok()).map_or(0, u64::from_le_bytes)
}
fn be(b: &[u8], at: usize, n: usize) -> u64 {
    b.get(at..at + n).map_or(0, |v| v.iter().fold(0, |a, x| a << 8 | u64::from(*x)))
}
fn word(b: &[u8], at: usize, n: usize) -> String {
    let raw = b.get(at..at + n).unwrap_or_default();
    String::from_utf8_lossy(raw.split(|c| *c == 0).next().unwrap_or_default()).into_owned()
}

/// The boot sector and the three metadata blocks of BitLocker.
pub fn bitlocker(dev: &dyn Dev) -> Result<Key, String> {
    let sector = u64::from(dev.sector());
    let read = |at: u64, n: usize| read_bytes(dev, at, n).map_err(|e| format!("The volume can't be read at {at}: {e}"));
    let boot = read(0, 4096)?;
    // a drive for BitLocker To Go starts with a small FAT, and has its values at another place
    let at = match boot.get(3..11) {
        Some(b) if b == FVE => 160,
        Some(b"MSWIN4.1") => 424,
        _ => return Err("The volume has no BitLocker boot sector.".into()),
    };
    if boot.get(at..at + 16) != Some(&FVE_GUID[..]) {
        return Err("The volume has a kind of BitLocker that Conqueror doesn't know.".into());
    }
    let blocks: Vec<u64> = (0..3).map(|i| u64le(&boot, at + 16 + i * 8)).collect();
    let mut ends: Vec<u64> = blocks.clone();
    ends.sort_unstable();
    let apart = ends.windows(2).all(|w| w[1].checked_sub(w[0]).is_some_and(|d| d >= FVE_BLOCK));
    let inside = blocks.iter().all(|b| b % sector == 0 && *b >= 4096 && b.checked_add(FVE_BLOCK).is_some_and(|e| e <= dev.size()));
    if !apart || !inside {
        return Err("The places of the BitLocker keys in the boot sector are not valid.".into());
    }
    let mut good = 0;
    for b in &blocks {
        // a damaged copy gets zeros as the others do
        let Ok(m) = read_bytes(dev, *b, 4096) else { continue };
        if m.get(..8) != Some(FVE) {
            continue;
        }
        if u16le(&m, 10) != 2 {
            return Err("The volume has an old kind of BitLocker that Conqueror doesn't know.".into());
        }
        if (0..3).any(|i| u64le(&m, 32 + i * 8) != blocks[i]) {
            return Err("The copies of the BitLocker data don't agree on the places of the keys.".into());
        }
        if u16le(&m, 8) * 16 > FVE_BLOCK {
            return Err("A block of the BitLocker data is larger than Conqueror knows.".into());
        }
        if u16le(&m, 12) != 4 || u16le(&m, 14) != 4 {
            return Err("BitLocker is not done with the encryption of this volume, so it has data without encryption.".into());
        }
        good += 1;
    }
    if good == 0 {
        return Err("No copy of the BitLocker data is valid.".into());
    }
    let mut ranges: Vec<(u64, u64)> = blocks.into_iter().map(|b| (b, FVE_BLOCK)).collect();
    ranges.push((0, sector.max(4096)));
    Ok(Key { text: "BitLocker", ranges })
}

/// All that is before the encrypted data of a LUKS volume: both headers and the areas of the key slots.
pub fn luks(dev: &dyn Dev) -> Result<Key, String> {
    let head = read_bytes(dev, 0, 4096).map_err(|e| format!("The volume can't be read: {e}"))?;
    let (text, end) = match (head.starts_with(b"LUKS\xba\xbe"), be(&head, 6, 2)) {
        (true, 1) => ("LUKS1", luks1(&head)?),
        _ => ("LUKS2", luks2(dev)?),
    };
    if end % u64::from(dev.sector()) != 0 || !(8192..=MOST).contains(&end) || end >= dev.size() {
        return Err("The place of the encrypted data in the LUKS header is not valid.".into());
    }
    Ok(Key { text, ranges: vec![(4096, end - 4096), (0, 4096)] })
}

/// The start of the encrypted data.
fn luks1(h: &[u8]) -> Result<u64, String> {
    if word(h, 8, 32).contains("null") {
        return Err("The volume has a LUKS header, but its data has no encryption.".into());
    }
    let (end, key) = (be(h, 104, 4) * 512, be(h, 108, 4));
    if end == 0 {
        return Err("The LUKS header belongs to data on another device.".into());
    }
    for slot in 0..8 {
        let at = 208 + slot * 48;
        let (from, stripes) = (be(h, at + 40, 4) * 512, be(h, at + 44, 4));
        if from < 592 || key.checked_mul(stripes).is_none_or(|n| n == 0 || from + n > end) {
            return Err("A key slot of the LUKS header is not where Conqueror expects it.".into());
        }
    }
    Ok(end)
}

/// The JSON of one LUKS2 header and its size, when the header at `at` is valid.
fn luks2_header(dev: &dyn Dev, at: u64, magic: &[u8]) -> Option<(Value, u64)> {
    let head = read_bytes(dev, at, 4096).ok()?;
    let size = be(&head, 8, 8);
    if !head.starts_with(magic) || be(&head, 6, 2) != 2 || !LUKS2_SIZES.contains(&size) || be(&head, 256, 8) != at {
        return None;
    }
    let mut all = read_bytes(dev, at, size as usize).ok()?;
    let sum = all.get(448..512)?.to_vec();
    all[448..512].fill(0);
    let own = match word(&head, 72, 32).as_str() {
        "sha256" => Sha256::digest(&all).to_vec(),
        "sha512" => Sha512::digest(&all).to_vec(),
        _ => return None,
    };
    if sum[..own.len()] != own[..] {
        return None;
    }
    let json = all[4096..].split(|c| *c == 0).next()?;
    Some((serde_json::from_slice(json).ok()?, size))
}

fn luks2(dev: &dyn Dev) -> Result<u64, String> {
    let first = luks2_header(dev, 0, b"LUKS\xba\xbe");
    let found = first.or_else(|| LUKS2_SIZES.iter().find_map(|at| luks2_header(dev, *at, b"SKUL\xba\xbe").filter(|h| h.1 == *at)));
    let Some((json, size)) = found else { return Err("The volume has no LUKS header that is valid.".into()) };
    let number = |v: &Value| v.as_str().and_then(|s| s.parse::<u64>().ok());
    let bad = || "The LUKS header has a value that Conqueror doesn't know.".to_string();
    // a change of the key that runs, or a feature of a later version
    if json["config"]["requirements"]["mandatory"].as_array().is_some_and(|m| !m.is_empty()) {
        return Err("The LUKS volume has a feature that Conqueror doesn't know, or its encryption is in work.".into());
    }
    let segments = json["segments"].as_object().filter(|s| !s.is_empty()).ok_or_else(bad)?;
    let mut end = u64::MAX;
    for s in segments.values() {
        if s["type"] != "crypt" || s["encryption"].as_str().is_none_or(|e| e.is_empty() || e.contains("null")) {
            return Err("A part of the LUKS volume has no encryption.".into());
        }
        end = end.min(number(&s["offset"]).ok_or_else(bad)?);
    }
    if end == 0 {
        return Err("The LUKS header belongs to data on another device.".into());
    }
    if end < 2 * size {
        return Err(bad());
    }
    for k in json["keyslots"].as_object().ok_or_else(bad)?.values() {
        let (at, len) = (number(&k["area"]["offset"]).ok_or_else(bad)?, number(&k["area"]["size"]).ok_or_else(bad)?);
        if at < 2 * size || at.checked_add(len).is_none_or(|e| e > end) {
            return Err("A key slot of the LUKS header is not where Conqueror expects it.".into());
        }
    }
    Ok(end)
}
