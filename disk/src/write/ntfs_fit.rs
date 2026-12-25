//! Makes an NTFS volume smaller while it is copied. Only the copy changes: the source is read.
//!
//! The clusters behind the new end go into free clusters before it. The run lists (in all records that have one), `$Bitmap`, `$BadClus`,
//! the boot sector with its backup and the MFT mirror get the new values. When a case is not completely clear, the answer is a refusal
//! with its reason: a volume that is not clean, a hibernated system, wrong cluster accounting, a run list that does not fit.
use std::collections::BTreeMap;

use crate::dev::{read_bytes, Dev};
use crate::fs::{u16le, u32le, u64le};
use crate::job::Fail;

/// 2^31 clusters: 8 TB with clusters of 4 KiB. It limits the memory for the bitmaps.
const MOST_CLUSTERS: u64 = 1 << 31;
const MOST_RECORDS: u64 = 1 << 26;
const PIECE: u64 = 1 << 20;

/// The plan of one volume.
#[derive(Debug, Default)]
pub struct Fit {
    /// What the copy takes, as (offset in the new volume, length, offset in the source), in rising order.
    pub ranges: Vec<(u64, u64, u64)>,
    /// New bytes, by their offset in the new volume. They replace what comes from the source.
    pub patches: BTreeMap<u64, Vec<u8>>,
    /// The offset of the backup boot sector in the new volume.
    pub backup_boot: u64,
    /// The bytes that move.
    pub moved: u64,
}

fn no(reason: impl Into<String>) -> Fail {
    Fail::new("check", reason)
}
fn damaged() -> Fail {
    no("The NTFS volume has a structure that Conqueror doesn't understand. Run chkdsk on it first.")
}

/// (first cluster or None for a hole, count)
type Run = (Option<u64>, u64);

struct Volume<'a> {
    dev: &'a dyn Dev,
    boot: Vec<u8>,
    bps: u64,
    cluster: u64,
    clusters: u64,
    record: usize,
    /// The runs of $MFT, without holes.
    mft: Vec<Run>,
    records: u64,
}

/// Puts the two last bytes of each 512 bytes back. False: the record is torn.
fn fixup(r: &mut [u8]) -> bool {
    let (at, count) = (usize::from(u16le(r, 4)), usize::from(u16le(r, 6)));
    if count != r.len() / 512 + 1 || at + count * 2 > 510 {
        return false;
    }
    for i in 1..count {
        let end = i * 512 - 2;
        if r[end..end + 2] != r[at..at + 2] {
            return false;
        }
        r.copy_within(at + i * 2..at + i * 2 + 2, end);
    }
    true
}

/// The reverse, with a new update sequence number.
fn protect(r: &mut [u8]) {
    let (at, count) = (usize::from(u16le(r, 4)), usize::from(u16le(r, 6)));
    let number = match u16le(r, at).wrapping_add(1) {
        0 | 0xFFFF => 1,
        n => n,
    };
    r[at..at + 2].copy_from_slice(&number.to_le_bytes());
    for i in 1..count {
        let end = i * 512 - 2;
        r.copy_within(end..end + 2, at + i * 2);
        r[end..end + 2].copy_from_slice(&number.to_le_bytes());
    }
}

/// (offset, length) of each attribute of a record. None: the list is broken.
fn attributes(r: &[u8]) -> Option<Vec<(usize, usize)>> {
    let used = u32le(r, 24) as usize;
    let mut at = usize::from(u16le(r, 20));
    let mut list = Vec::new();
    loop {
        if used > r.len() || at + 4 > used {
            return None;
        }
        if u32le(r, at) == u32::MAX {
            return Some(list);
        }
        let len = u32le(r, at + 4) as usize;
        if len < 24 || !len.is_multiple_of(8) || at.checked_add(len).is_none_or(|e| e > used) {
            return None;
        }
        list.push((at, len));
        at += len;
    }
}

fn name_is(a: &[u8], want: &str) -> bool {
    let (len, at) = (usize::from(a[9]), usize::from(u16le(a, 10)));
    let text: Vec<u16> = want.encode_utf16().collect();
    len == text.len() && a.get(at..at + len * 2).is_some_and(|b| text.iter().enumerate().all(|(i, c)| u16le(b, i * 2) == *c))
}

fn value(a: &[u8]) -> Option<&[u8]> {
    if a[8] != 0 {
        return None;
    }
    let (len, at) = (u32le(a, 16) as usize, usize::from(u16le(a, 20)));
    a.get(at..at.checked_add(len)?)
}

fn decode(a: &[u8], clusters: u64) -> Option<Vec<Run>> {
    if a.len() < 64 {
        return None;
    }
    let b = a.get(usize::from(u16le(a, 32))..)?;
    let (mut at, mut lcn, mut total, mut list) = (0usize, 0i64, 0u64, Vec::new());
    loop {
        let head = *b.get(at)?;
        if head == 0 {
            return Some(list);
        }
        let (ln, on) = (usize::from(head & 15), usize::from(head >> 4));
        at += 1;
        if ln == 0 || ln > 8 || on > 8 {
            return None;
        }
        let len = b.get(at..at + ln)?.iter().rev().fold(0u64, |v, c| v << 8 | u64::from(*c));
        at += ln;
        total = total.checked_add(len).filter(|t| *t <= 1 << 50)?;
        if len == 0 {
            return None;
        }
        if on == 0 {
            list.push((None, len));
            continue;
        }
        let raw = b.get(at..at + on)?.iter().rev().fold(0u64, |v, c| v << 8 | u64::from(*c));
        at += on;
        let shift = 64 - on as u32 * 8;
        lcn = lcn.checked_add((raw << shift) as i64 >> shift)?;
        if lcn < 0 || (lcn as u64).checked_add(len).is_none_or(|e| e > clusters) {
            return None;
        }
        list.push((Some(lcn as u64), len));
    }
}

/// The shortest bytes of a signed number.
fn signed(v: i64) -> Vec<u8> {
    let mut n = 1;
    while n < 8 && (v < -(1i64 << (n * 8 - 1)) || v >= 1i64 << (n * 8 - 1)) {
        n += 1;
    }
    v.to_le_bytes()[..n].to_vec()
}

fn encode(runs: &[Run]) -> Vec<u8> {
    let (mut out, mut last) = (Vec::new(), 0i64);
    for (lcn, len) in runs {
        let size = signed(*len as i64);
        let offset = lcn.map_or_else(Vec::new, |l| {
            let v = signed(l as i64 - last);
            last = l as i64;
            v
        });
        out.push((offset.len() << 4 | size.len()) as u8);
        out.extend_from_slice(&size);
        out.extend_from_slice(&offset);
    }
    out.push(0);
    out
}

fn add(list: &mut Vec<Run>, lcn: Option<u64>, len: u64) {
    if len == 0 {
        return;
    }
    if let Some(last) = list.last_mut() {
        if matches!((last.0, lcn), (Some(a), Some(b)) if a + last.1 == b) || (last.0.is_none() && lcn.is_none()) {
            last.1 += len;
            return;
        }
    }
    list.push((lcn, len));
}

/// Writes a new run list into the attribute at `at`. The attributes behind it move when it becomes longer.
fn set_runs(r: &mut [u8], at: usize, runs: &[Run]) -> Result<(), Fail> {
    let len = u32le(r, at + 4) as usize;
    let start = usize::from(u16le(r, at + 32));
    let bytes = encode(runs);
    let new_len = len.max((start + bytes.len()).next_multiple_of(8));
    let used = u32le(r, 24) as usize;
    let grow = new_len - len;
    if used + grow > r.len() {
        return Err(no("A list of file fragments doesn't fit in its file record after the move. Defragment the volume first."));
    }
    r.copy_within(at + len..used, at + new_len);
    r[at + start..at + new_len].fill(0);
    r[at + start..at + start + bytes.len()].copy_from_slice(&bytes);
    r[at + 4..at + 8].copy_from_slice(&(new_len as u32).to_le_bytes());
    r[24..28].copy_from_slice(&((used + grow) as u32).to_le_bytes());
    Ok(())
}

struct Bits(Vec<u8>);
impl Bits {
    fn get(&self, n: u64) -> bool {
        self.0[(n / 8) as usize] >> (n % 8) & 1 != 0
    }
    fn set(&mut self, n: u64) {
        self.0[(n / 8) as usize] |= 1 << (n % 8);
    }
}

impl<'a> Volume<'a> {
    fn open(dev: &'a dyn Dev) -> Result<Volume<'a>, Fail> {
        let boot = read_bytes(dev, 0, 512)?;
        let bps = u64::from(u16le(&boot, 11));
        let spc = match boot[13] {
            n @ 0..=0x80 => u64::from(n),
            n => 1u64 << (256 - u32::from(n)).min(40),
        };
        let cluster = bps.saturating_mul(spc);
        if &boot[3..11] != b"NTFS    " || !matches!(bps, 512 | 4096) || !spc.is_power_of_two() || cluster > 2 << 20 {
            return Err(damaged());
        }
        let clusters = u64le(&boot, 0x28) / spc;
        if clusters == 0 || clusters.checked_mul(cluster).is_none_or(|n| n > dev.size()) {
            return Err(damaged());
        }
        if clusters > MOST_CLUSTERS {
            return Err(no("The volume is too large to make smaller here."));
        }
        let record = match boot[0x40] as i8 {
            n @ 1.. => cluster.saturating_mul(n as u64),
            n => 1u64 << u32::from(n.unsigned_abs()).min(40),
        };
        if !matches!(record, 1024 | 2048 | 4096) {
            return Err(damaged());
        }
        let first = u64le(&boot, 0x30);
        if first >= clusters {
            return Err(damaged());
        }
        let mut v = Volume { dev, boot, bps, cluster, clusters, record: record as usize, mft: vec![(Some(first), record.div_ceil(cluster))], records: 1 };
        v.find_mft()?;
        Ok(v)
    }

    /// The bytes of a stream. Holes are refused.
    fn stream(&self, runs: &[Run], offset: u64, len: usize) -> Result<Vec<u8>, Fail> {
        let mut out = Vec::with_capacity(len);
        let (mut vcn_byte, end) = (0u64, offset + len as u64);
        for (lcn, count) in runs {
            let size = count * self.cluster;
            let (from, to) = (offset.max(vcn_byte), end.min(vcn_byte + size));
            if from < to {
                let lcn = lcn.ok_or_else(damaged)?;
                out.extend(read_bytes(self.dev, lcn * self.cluster + (from - vcn_byte), (to - from) as usize)?);
            }
            vcn_byte += size;
        }
        if out.len() != len {
            return Err(damaged());
        }
        Ok(out)
    }

    /// A record with its fixups done. None: it is not a record in use.
    fn check_record(&self, r: &mut [u8]) -> Result<bool, Fail> {
        if &r[..4] == b"BAAD" {
            return Err(damaged());
        }
        if &r[..4] != b"FILE" {
            return Ok(false);
        }
        let used = u16le(r, 22) & 1 != 0;
        if !fixup(r) {
            return if used { Err(damaged()) } else { Ok(false) };
        }
        Ok(used)
    }

    fn record(&self, n: u64) -> Result<Vec<u8>, Fail> {
        if n >= self.records {
            return Err(damaged());
        }
        let mut r = self.stream(&self.mft, n * self.record as u64, self.record)?;
        if !self.check_record(&mut r)? {
            return Err(damaged());
        }
        Ok(r)
    }

    /// The first attribute of a type and name in a record.
    fn find<'r>(r: &'r [u8], kind: u32, name: &str) -> Option<&'r [u8]> {
        attributes(r)?.into_iter().map(|(at, len)| &r[at..at + len]).find(|a| u32le(a, 0) == kind && name_is(a, name))
    }

    fn find_mft(&mut self) -> Result<(), Fail> {
        let mut zero = self.stream(&self.mft, 0, self.record)?;
        if !self.check_record(&mut zero)? {
            return Err(damaged());
        }
        let data = Self::find(&zero, 0x80, "").filter(|a| a[8] != 0 && u64le(a, 16) == 0).ok_or_else(damaged)?;
        let size = u64le(data, 48);
        self.mft = decode(data, self.clusters).ok_or_else(damaged)?;
        // the other parts of a long $MFT are in records that the first part describes
        let mut extensions = Vec::new();
        if let Some(a) = Self::find(&zero, 0x20, "") {
            let list = match value(a) {
                Some(v) => v.to_vec(),
                None => {
                    let len = u64le(a, 48);
                    if len > 1 << 18 {
                        return Err(damaged());
                    }
                    self.stream(&decode(a, self.clusters).ok_or_else(damaged)?, 0, len as usize)?
                }
            };
            let mut at = 0;
            while at + 26 <= list.len() {
                let len = usize::from(u16le(&list, at + 4));
                let n = u64le(&list, at + 16) & 0xFFFF_FFFF_FFFF;
                if u32le(&list, at) == 0x80 && n != 0 {
                    extensions.push((u64le(&list, at + 8), n));
                }
                if len < 26 {
                    break;
                }
                at += len;
            }
        }
        extensions.sort_unstable();
        for (vcn, n) in extensions.into_iter().take(4096) {
            let have: u64 = self.mft.iter().map(|r| r.1).sum();
            self.records = (have.saturating_mul(self.cluster) / self.record as u64).min(MOST_RECORDS);
            let r = self.record(n)?;
            let part = Self::find(&r, 0x80, "").filter(|a| a[8] != 0 && u64le(a, 16) == vcn && vcn == have).ok_or_else(damaged)?;
            self.mft.extend(decode(part, self.clusters).ok_or_else(damaged)?);
        }
        let have: u64 = self.mft.iter().map(|r| r.1).try_fold(0u64, u64::checked_add).ok_or_else(damaged)?;
        self.records = size / self.record as u64;
        if self.mft.iter().any(|r| r.0.is_none()) || self.records < 16 || self.records > MOST_RECORDS || have.checked_mul(self.cluster).is_none_or(|n| n < size || n > self.dev.size()) {
            return Err(damaged());
        }
        Ok(())
    }

    /// Calls `f` for each record in use.
    fn each(&self, f: &mut dyn FnMut(u64, &[u8]) -> Result<(), Fail>) -> Result<(), Fail> {
        let size = self.record as u64;
        let mut n = 0;
        while n < self.records {
            let count = (PIECE / size).min(self.records - n);
            let mut data = self.stream(&self.mft, n * size, (count * size) as usize)?;
            for (i, r) in data.chunks_exact_mut(self.record).enumerate() {
                if self.check_record(r)? {
                    f(n + i as u64, r)?;
                }
            }
            n += count;
        }
        Ok(())
    }

    /// The volume was closed well: no dirty flag, an empty or clean log, no hibernated system.
    fn clean(&self) -> Result<(), Fail> {
        let r = self.record(3)?;
        let info = Self::find(&r, 0x70, "").and_then(value).filter(|v| v.len() >= 12).ok_or_else(damaged)?;
        // dirty, log to resize, upgrade, mounted on NT 4, a delete or a repair that did not end
        if u16le(info, 10) & 0x3F != 0 {
            return Err(no("Windows didn't close this volume cleanly. Run chkdsk on it, then try again."));
        }
        let unclean = || no("The NTFS log still has changes. Start Windows with this volume and shut it down fully, then try again.");
        let r = self.record(2)?;
        let log = Self::find(&r, 0x80, "").filter(|a| a[8] != 0).ok_or_else(damaged)?;
        let runs = decode(log, self.clusters).ok_or_else(damaged)?;
        if u64le(log, 48) < 8192 {
            return Err(damaged());
        }
        let pages = self.stream(&runs, 0, 8192)?;
        let mut newest: Option<(u64, bool)> = None;
        for page in pages.chunks(4096) {
            if &page[..4] != b"RSTR" {
                continue;
            }
            let at = usize::from(u16le(page, 0x18));
            let Some(area) = page.get(at..at + 16) else { return Err(unclean()) };
            let clean = u16le(area, 12) == 0xFFFF || u16le(area, 14) & 2 != 0;
            if newest.is_none_or(|n| u64le(area, 0) > n.0) {
                newest = Some((u64le(area, 0), clean));
            }
        }
        match newest {
            Some((_, true)) => Ok(()),
            None if pages.iter().all(|b| *b == 0xFF) => Ok(()),
            _ => Err(unclean()),
        }
    }

    /// The clusters that the attributes of all records use, checked against $Bitmap. Also the bad clusters of $BadClus.
    fn usage(&self, end: u64) -> Result<(Bits, Vec<(u64, u64)>), Fail> {
        let r = self.record(6)?;
        let map = Self::find(&r, 0x80, "").filter(|a| a[8] != 0 && u64le(a, 16) == 0).ok_or_else(damaged)?;
        let need = self.clusters.div_ceil(8) as usize;
        if u64le(map, 48) < need as u64 {
            return Err(damaged());
        }
        let map = self.stream(&decode(map, self.clusters).ok_or_else(damaged)?, 0, need)?;
        let map = Bits(map);
        let mut claimed = Bits(vec![0; need]);
        let mut bad = Vec::new();
        let mut hibernation = Vec::new();
        self.each(&mut |n, r| {
            for (at, len) in attributes(r).ok_or_else(damaged)? {
                let a = &r[at..at + len];
                if u32le(a, 0) == 0x30 {
                    let name = value(a).filter(|v| v.len() >= 66 && u64le(v, 0) & 0xFFFF_FFFF_FFFF == 5);
                    let is = |v: &[u8]| v.get(66..66 + usize::from(v[64]) * 2).is_some_and(|t| String::from_utf16_lossy(&t.chunks_exact(2).map(|c| u16le(c, 0)).collect::<Vec<_>>()).eq_ignore_ascii_case("hiberfil.sys"));
                    if name.is_some_and(is) {
                        hibernation.push(n);
                    }
                }
                if a[8] == 0 {
                    continue;
                }
                let is_bad = n == 8 && u32le(a, 0) == 0x80 && name_is(a, "$Bad");
                if is_bad && u64le(a, 16) != 0 {
                    return Err(damaged());
                }
                for (lcn, count) in decode(a, self.clusters).ok_or_else(damaged)? {
                    let Some(lcn) = lcn else { continue };
                    for c in lcn..lcn + count {
                        if !map.get(c) || claimed.get(c) {
                            return Err(no("The NTFS volume counts its space wrong. Run chkdsk on it first."));
                        }
                        claimed.set(c);
                    }
                    if is_bad {
                        bad.push((lcn, count));
                    }
                }
            }
            Ok(())
        })?;
        if (end..self.clusters).any(|c| map.get(c) && !claimed.get(c)) {
            return Err(no("The NTFS volume has space that no file owns. Run chkdsk on it first."));
        }
        for n in hibernation {
            let r = self.record(n)?;
            if let Some(a) = Self::find(&r, 0x80, "").filter(|a| a[8] != 0 && u64le(a, 48) >= 4) {
                let runs = decode(a, self.clusters).ok_or_else(damaged)?;
                if runs.first().is_some_and(|r| r.0.is_some()) && self.stream(&runs, 0, 4)?.eq_ignore_ascii_case(b"hibr") {
                    return Err(no("Windows is hibernated on this volume. Start it and shut it down fully, then try again."));
                }
            }
        }
        // the map as it was: clusters that no file owns stay used, so nothing moves onto them
        Ok((map, bad))
    }
}

/// True when the volume was closed well: then its $Bitmap has each cluster that is in use.
pub fn closed_well(dev: &dyn Dev) -> bool {
    Volume::open(dev).and_then(|v| v.clean()).is_ok()
}

/// The bytes of the volume, with its backup boot sector.
pub fn volume_bytes(dev: &dyn Dev) -> Result<u64, Fail> {
    let boot = read_bytes(dev, 0, 512)?;
    u64le(&boot, 0x28).checked_add(1).and_then(|s| s.checked_mul(u64::from(u16le(&boot, 11)))).ok_or_else(damaged)
}

/// An estimate of the smallest length of the volume, in bytes: the used space and a small reserve.
pub fn smallest(dev: &dyn Dev) -> Result<u64, Fail> {
    let v = Volume::open(dev)?;
    let (map, bad) = v.usage(v.clusters)?;
    let bad: u64 = bad.iter().map(|b| b.1).sum();
    let used = (0..v.clusters).filter(|c| map.get(*c)).count() as u64 - bad;
    let clusters = used + (used / 50).max(((4 << 20) / v.cluster).max(16));
    Ok(((clusters * (v.cluster / v.bps) + 1) * v.bps).next_multiple_of(1 << 20))
}

/// The plan for a volume in a partition of `length` bytes that is smaller than the volume.
pub fn plan(dev: &dyn Dev, length: u64) -> Result<Fit, Fail> {
    let v = Volume::open(dev)?;
    let (cs, spc) = (v.cluster, v.cluster / v.bps);
    let total = (length / v.bps).saturating_sub(1);
    let end = total / spc;
    let too_small = || no("The files on this volume don't fit in a partition of this size.");
    if end >= v.clusters {
        return Err(Fail::new("engine", "The volume does not need to become smaller."));
    }
    if end < 64 {
        return Err(too_small());
    }
    v.clean()?;
    let (map, bad) = v.usage(end)?;

    // the new places
    let mut new = Bits(vec![0; (end.div_ceil(64) * 8) as usize]);
    for c in 0..end {
        if map.get(c) {
            new.set(c);
        }
    }
    let mut free = 0u64;
    let mut moves: Vec<(u64, u64, u64)> = Vec::new(); // (from, to, count)
    let mut changed: BTreeMap<u64, Vec<(usize, Vec<Run>)>> = BTreeMap::new();
    let bad_below: Vec<(u64, u64)> = bad.iter().filter(|b| b.0 < end).map(|b| (b.0, b.1.min(end - b.0))).collect();
    v.each(&mut |n, r| {
        let mut here = Vec::new();
        for (at, len) in attributes(r).ok_or_else(damaged)? {
            let a = &r[at..at + len];
            if a[8] == 0 || (n == 8 && u32le(a, 0) == 0x80 && name_is(a, "$Bad")) {
                continue;
            }
            let runs = decode(a, v.clusters).ok_or_else(damaged)?;
            if !runs.iter().any(|(l, c)| l.is_some_and(|l| l + c > end)) {
                continue;
            }
            // the mirror of the MFT must be in one piece
            let whole = n == 1 && u32le(a, 0) == 0x80;
            let mut list = Vec::new();
            for (lcn, count) in runs {
                let Some(lcn) = lcn else {
                    add(&mut list, None, count);
                    continue;
                };
                let keep = if whole && lcn + count > end { 0 } else { end.saturating_sub(lcn).min(count) };
                add(&mut list, Some(lcn), keep);
                let (mut from, mut left) = (lcn + keep, count - keep);
                while left > 0 {
                    while free < end && new.get(free) {
                        free += 1;
                    }
                    if whole {
                        // the first run of free clusters that is long enough
                        let mut at = free;
                        let mut have = 0;
                        while have < left && at + have < end {
                            if new.get(at + have) {
                                at += have + 1;
                                have = 0;
                            } else {
                                have += 1;
                            }
                        }
                        if have < left {
                            return Err(too_small());
                        }
                        (at..at + left).for_each(|c| new.set(c));
                        moves.push((from, at, left));
                        add(&mut list, Some(at), left);
                        break;
                    }
                    if free >= end {
                        return Err(too_small());
                    }
                    let mut take = 0;
                    while take < left && free + take < end && !new.get(free + take) {
                        new.set(free + take);
                        take += 1;
                    }
                    moves.push((from, free, take));
                    add(&mut list, Some(free), take);
                    (from, left, free) = (from + take, left - take, free + take);
                }
            }
            here.push((at, list));
        }
        if !here.is_empty() {
            changed.insert(n, here);
        }
        Ok(())
    })?;

    let mut fit = Fit { backup_boot: total * v.bps, moved: moves.iter().map(|m| m.2 * cs).sum(), ..Default::default() };

    // the records that change: the files that moved, $Bitmap and $BadClus
    let mirrored = 4.max(cs / v.record as u64).min(v.records);
    for n in [6, 8].into_iter().chain(0..4) {
        changed.entry(n).or_default();
    }
    let mut records: BTreeMap<u64, Vec<u8>> = BTreeMap::new();
    let mut mirror = Vec::new();
    let mut bitmap = Vec::new();
    let bitmap_size = (end.div_ceil(64) * 8) as usize;
    for (n, mut list) in changed {
        let mut r = v.record(n)?;
        // from the end, so the offsets in front stay right
        list.sort_by_key(|l| std::cmp::Reverse(l.0));
        for (at, runs) in &list {
            set_runs(&mut r, *at, runs)?;
        }
        if n == 6 || n == 8 {
            let (name, size) = if n == 6 { ("", bitmap_size as u64) } else { ("$Bad", end * cs) };
            let (at, _) = attributes(&r)
                .ok_or_else(damaged)?
                .into_iter()
                .find(|(at, len)| u32le(&r, *at) == 0x80 && name_is(&r[*at..*at + *len], name))
                .ok_or_else(damaged)?;
            if r[at + 8] == 0 || u64le(&r, at + 16) != 0 {
                return Err(damaged());
            }
            if n == 8 {
                let mut runs = Vec::new();
                let mut done = 0;
                let mut sorted = bad_below.clone();
                sorted.sort_unstable();
                for (lcn, count) in sorted {
                    add(&mut runs, None, lcn - done);
                    add(&mut runs, Some(lcn), count);
                    done = lcn + count;
                }
                add(&mut runs, None, end - done);
                set_runs(&mut r, at, &runs)?;
                r[at + 24..at + 32].copy_from_slice(&(end - 1).to_le_bytes());
                r[at + 40..at + 48].copy_from_slice(&size.to_le_bytes());
                r[at + 48..at + 56].copy_from_slice(&size.to_le_bytes());
                let initialized = u64le(&r, at + 56).min(size);
                r[at + 56..at + 64].copy_from_slice(&initialized.to_le_bytes());
            } else {
                let a = &r[at..at + u32le(&r, at + 4) as usize];
                bitmap = decode(a, v.clusters).ok_or_else(damaged)?;
                if u64le(a, 40) < size {
                    return Err(damaged());
                }
                r[at + 48..at + 56].copy_from_slice(&size.to_le_bytes());
                r[at + 56..at + 64].copy_from_slice(&size.to_le_bytes());
            }
        }
        if n == 1 {
            let a = Volume::find(&r, 0x80, "").ok_or_else(damaged)?;
            mirror = decode(a, v.clusters).ok_or_else(damaged)?;
        }
        records.insert(n, r);
    }
    let mft = remap(&v.mft, &moves, end).ok_or_else(damaged)?;
    if mirror.len() != 1 {
        return Err(damaged());
    }
    let mirror_at = mirror[0].0.ok_or_else(damaged)?;
    let mft_at = mft.first().and_then(|r| r.0).ok_or_else(damaged)?;

    // new records at their new places, and the first ones also in the mirror
    for (n, r) in &mut records {
        protect(r);
        put_stream(&mut fit.patches, &mft, cs, n * v.record as u64, r).ok_or_else(damaged)?;
        if *n < mirrored {
            put_stream(&mut fit.patches, &mirror, cs, n * v.record as u64, r).ok_or_else(damaged)?;
        }
    }
    for c in end..bitmap_size as u64 * 8 {
        new.set(c);
    }
    let mut data = new.0.clone();
    data.resize(data.len().next_multiple_of(cs as usize), 0);
    put_stream(&mut fit.patches, &bitmap, cs, 0, &data).ok_or_else(damaged)?;

    let mut boot = read_bytes(v.dev, 0, v.bps as usize)?;
    boot[..512].copy_from_slice(&v.boot);
    boot[0x28..0x30].copy_from_slice(&total.to_le_bytes());
    boot[0x30..0x38].copy_from_slice(&mft_at.to_le_bytes());
    boot[0x38..0x40].copy_from_slice(&mirror_at.to_le_bytes());
    fit.patches.insert(0, boot.clone());
    fit.patches.insert(fit.backup_boot, boot);

    // what to copy: each used cluster of the new map, from its old place
    let mut targets: Vec<(u64, u64, u64)> = moves.iter().map(|m| (m.1, m.2, m.0)).collect();
    targets.sort_unstable();
    let mut next = 0;
    let mut c = 0;
    while c < end {
        if let Some((to, count, from)) = targets.get(next).copied().filter(|t| t.0 == c) {
            fit.ranges.push((to * cs, count * cs, from * cs));
            c += count;
            next += 1;
            continue;
        }
        if !new.get(c) {
            c += 1;
            continue;
        }
        let stop = targets.get(next).map_or(end, |t| t.0);
        let from = c;
        while c < stop && new.get(c) {
            c += 1;
        }
        fit.ranges.push((from * cs, (c - from) * cs, from * cs));
    }
    Ok(fit)
}

/// The runs of a stream after the moves. A part that is already before the end stays.
fn remap(runs: &[Run], moves: &[(u64, u64, u64)], end: u64) -> Option<Vec<Run>> {
    let mut out = Vec::new();
    for (lcn, count) in runs {
        let (mut at, stop) = ((*lcn)?, (*lcn)? + count);
        while at < stop {
            if at < end {
                let n = stop.min(end) - at;
                add(&mut out, Some(at), n);
                at += n;
            } else {
                let m = moves.iter().find(|m| m.0 <= at && at < m.0 + m.2)?;
                let n = stop.min(m.0 + m.2) - at;
                add(&mut out, Some(m.1 + (at - m.0)), n);
                at += n;
            }
        }
    }
    Some(out)
}

/// Puts bytes of a stream at their places on the volume. One patch for each cluster or part of a cluster.
fn put_stream(patches: &mut BTreeMap<u64, Vec<u8>>, runs: &[Run], cluster: u64, mut offset: u64, mut data: &[u8]) -> Option<()> {
    let mut start = 0u64;
    for (lcn, count) in runs {
        let size = count * cluster;
        while !data.is_empty() && offset >= start && offset < start + size {
            let n = (data.len() as u64).min(cluster - (offset - start) % cluster) as usize;
            patches.insert((*lcn)? * cluster + (offset - start), data[..n].to_vec());
            offset += n as u64;
            data = &data[n..];
        }
        start += size;
    }
    data.is_empty().then_some(())
}
