//! A volume that partclone saved, image versions 0001 and 0002, read only. The file can be packed with gzip or zstd and split.
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use super::packed::{crc32, kind, Kind, Packed};
use super::{bad, damaged, pieces, unsupported, within, Hole, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::job::Fail;
use crate::fs::{u16le, u32le, u64le};

const MAGIC: &[u8] = b"partclone-image";
/// The most blocks of a volume: 256 MiB of bits.
const MOST_BLOCKS: u64 = 1 << 31;
const MOST_STRIP: u64 = 64 << 20;
/// Words of the bitmap for one number of the index.
const GROUP: usize = 8;

#[derive(Clone, Copy, PartialEq)]
enum Sum {
    None,
    /// Image version 0001: CRC-32 of only the first byte of a block, once for each byte of the block. It goes on over all blocks.
    First,
    Crc32,
    Xxh64,
    Xxh128,
}

/// The check of the checksums. `next`: the strip that comes next in a check that goes on over all strips.
struct Check {
    next: u64,
    crc: u32,
    /// The first strip with a wrong checksum: all after it are not known.
    wrong: Option<u64>,
}

pub struct Partclone {
    data: Packed,
    size: u64,
    block: u64,
    bits: Vec<u64>,
    /// Used blocks before each group of words.
    before: Vec<u32>,
    used: u64,
    /// The start of the data in the file.
    start: u64,
    sum: Sum,
    /// The bytes of a checksum in the file.
    sum_size: u64,
    /// Blocks before each checksum.
    strip: u64,
    /// Each checksum is only about its strip.
    own: bool,
    pub fs: String,
    check: Mutex<Check>,
    last: Mutex<(u64, Arc<Vec<u8>>)>,
}

/// The name after `s` in the row of the program `split`: aa, ab … yz, zaaa … zyzz, zzaaaa. With another length there is no longer form.
fn after(s: &str) -> Option<String> {
    let z = s.bytes().take_while(|b| *b == b'z').count();
    let wide = s.len() == 2 * z + 2 || s.len() == 2 && z == 0;
    let mut body = s.as_bytes().to_vec();
    for i in (0..body.len()).rev() {
        if body[i] < b'z' {
            body[i] += 1;
            if wide && i == z && body[i] == b'z' {
                return Some(format!("{}{}", "z".repeat(z + 1), "a".repeat(z + 3)));
            }
            return String::from_utf8(body).ok();
        }
        body[i] = b'a';
    }
    None
}

/// All files of a split image, in order. `path` can be any of them, or the one file of an image that is not split.
pub fn parts(path: &Path) -> Result<Vec<PathBuf>, Fail> {
    let name = path.file_name().and_then(|n| n.to_str()).unwrap_or("");
    let Some((stem, end)) = name.rsplit_once('.').filter(|(_, e)| (2..=12).contains(&e.len()) && e.bytes().all(|b| b.is_ascii_lowercase())) else { return Ok(vec![path.to_path_buf()]) };
    let folder = path.parent().unwrap_or(Path::new("."));
    let mut have: Vec<String> = Vec::new();
    for e in fs::read_dir(folder)? {
        let n = e?.file_name();
        let part = n.to_str().and_then(|n| n.strip_prefix(stem)?.strip_prefix('.')).filter(|e| e.len() >= 2 && e.bytes().all(|b| b.is_ascii_lowercase()));
        have.extend(part.map(str::to_string));
    }
    let mut at = if have.iter().any(|h| h == "aa") { "aa".to_string() } else { "a".repeat(end.len()) };
    let first = at.len();
    if !have.contains(&at) {
        // ".gz" and ".zst" are not parts, and a part without the first one is not enough
        return if ["gz", "zst", "uncomp", "img"].contains(&end) { Ok(vec![path.to_path_buf()]) } else { Err(damaged(format!("the file {stem}.{at} is missing"))) };
    }
    let mut list = Vec::new();
    while let Some(i) = have.iter().position(|h| *h == at) {
        have.swap_remove(i);
        list.push(folder.join(format!("{stem}.{at}")));
        match after(&at) {
            Some(n) => at = n,
            None => break,
        }
    }
    if let Some(h) = have.iter().find(|h| *h != "gz" && (h.len() == first || first == 2 && h.starts_with('z'))) {
        return Err(damaged(format!("a file between {} and {stem}.{h} is missing", list[list.len() - 1].file_name().unwrap_or_default().to_string_lossy())));
    }
    Ok(list)
}

/// True when the file, also after gzip or zstd, starts as an image of partclone.
pub fn is(path: &Path) -> bool {
    let test = || -> Option<bool> {
        let src = Src::open(path, false).ok()?;
        let head = src.vec(0, src.size().min(512) as usize).ok()?;
        if kind(&head) == Kind::Plain {
            // a later part of a split file has no sign of its own
            let list = if head.starts_with(MAGIC) { return Some(true) } else { parts(path).ok()? };
            if list.len() < 2 || list[0] == path {
                return Some(false);
            }
            return Some(is(&list[0]));
        }
        let mut b = [0; 15];
        Packed::open(Src::open_all(&parts(path).ok()?, false).ok()?).ok()?.read(0, &mut b).ok()?;
        Some(b == MAGIC)
    };
    test().unwrap_or(false)
}

fn first_bytes(crc: u32, byte: u8, times: u64) -> u32 {
    let piece = [byte; 512];
    (0..times / 512).fold(crc, |c, _| crc32(c, &piece))
}

impl Partclone {
    pub fn open(path: &Path, direct: bool) -> Result<Partclone, Fail> {
        Partclone::new(Packed::open(Src::open_all(&parts(path)?, direct)?)?)
    }

    pub fn new(data: Packed) -> Result<Partclone, Fail> {
        let mut h = vec![0; 110];
        data.read(0, &mut h)?;
        if !h.starts_with(MAGIC) {
            return Err(damaged("it does not start as an image of partclone"));
        }
        let word = |b: &[u8]| String::from_utf8_lossy(b.split(|c| *c == 0).next().unwrap_or_default()).trim().to_string();
        let (sum, sum_size, strip, own, fs, size, total, block, start, bytes);
        match &h[30..34] {
            b"0001" => {
                (fs, block, size, total) = (word(&h[15..30]), u64::from(u32le(&h, 36)), u64le(&h, 40), u64le(&h, 48));
                (sum, sum_size, strip, own) = (Sum::First, 4, 1, false);
                (start, bytes) = (4160, true);
            }
            b"0002" => {
                match u16le(&h, 34) {
                    0xC0DE => {}
                    0xDEC0 => return Err(unsupported("it is from a big-endian computer")),
                    _ => return Err(damaged("the header is wrong")),
                }
                if crc32(!0, &h[..106]) != u32le(&h, 106) {
                    return Err(damaged("the checksum of the header is wrong"));
                }
                (fs, size, total, block) = (word(&h[36..52]), u64le(&h, 52), u64le(&h, 60), u64::from(u32le(&h, 84)));
                let n = u64::from(u16le(&h, 98));
                sum = match (u16le(&h, 96), n) {
                    (0, _) => Sum::None,
                    (0x20, 4) => Sum::Crc32,
                    (0x30, 8) => Sum::Xxh64,
                    (0x31, 16) => Sum::Xxh128,
                    _ => return Err(unsupported("its kind of checksum is unknown")),
                };
                own = h[104] != 0;
                sum_size = if sum == Sum::None { 0 } else { n };
                strip = if sum == Sum::None { 256 } else { u64::from(u32le(&h, 100)) };
                bytes = match h[105] {
                    1 => false,
                    8 => true,
                    _ => return Err(unsupported("it has no map of its blocks")),
                };
                start = 110;
            }
            _ => return Err(unsupported("its version of partclone is unknown")),
        }
        if !(512..=16 << 20).contains(&block) || block % 512 != 0 || strip == 0 || strip.checked_mul(block).is_none_or(|n| n > MOST_STRIP) {
            return Err(damaged("the block size is wrong"));
        }
        if total == 0 || total > MOST_BLOCKS || size > MOST_SIZE || total * block > MOST_SIZE {
            return Err(damaged("the size of the volume is wrong"));
        }
        // the map, in pieces: a wrong size does not take memory first
        let length = if bytes { total } else { total.div_ceil(8) };
        let mut bits: Vec<u64> = Vec::new();
        let mut crc = !0;
        let mut piece = vec![0; 1 << 16];
        let mut at = 0;
        while at < length {
            let p = &mut piece[..(length - at).min(1 << 16) as usize];
            data.read(start + at, p)?;
            crc = crc32(crc, p);
            for (i, b) in p.iter().enumerate() {
                let i = at as usize + i;
                let (word, value) = if bytes { (i / 64, u64::from(*b == 1) << (i % 64)) } else { (i / 8, u64::from(*b) << (i % 8 * 8)) };
                if bits.len() <= word {
                    bits.push(0);
                }
                bits[word] |= value;
            }
            at += p.len() as u64;
        }
        if total % 64 != 0 {
            if let Some(l) = bits.last_mut() {
                *l &= (1 << (total % 64)) - 1;
            }
        }
        let mut start = start + length;
        if &h[30..34] == b"0001" {
            let mut m = [0; 8];
            data.read(start, &mut m)?;
            if &m != b"BiTmAgIc" {
                return Err(damaged("the map of the blocks is wrong"));
            }
            start += 8;
        } else {
            let mut m = [0; 4];
            data.read(start, &mut m)?;
            if u32::from_le_bytes(m) != crc {
                return Err(damaged("the checksum of the map is wrong"));
            }
            start += 4;
        }
        let mut before = Vec::with_capacity(bits.len() / GROUP + 1);
        let mut used = 0u64;
        for g in bits.chunks(GROUP) {
            before.push(used as u32);
            used += g.iter().map(|w| u64::from(w.count_ones())).sum::<u64>();
        }
        let size = size.max(total * block).next_multiple_of(512);
        let check = Mutex::new(Check { next: 0, crc: !0, wrong: None });
        let mut p = Partclone { data, size, block, bits, before, used, start, sum, sum_size, strip, own, fs, check, last: Mutex::new((u64::MAX, Arc::default())) };
        if sum == Sum::First && used > 1 {
            p.sum_size = p.old_size()?;
        }
        Ok(p)
    }

    /// Image version 0001: an old build for 64 bits wrote 8 bytes for each checksum. The second block tells.
    fn old_size(&self) -> Result<u64, Fail> {
        let mut first = [0; 1];
        self.data.read(self.start, &mut first)?;
        let crc = first_bytes(!0, first[0], self.block);
        for n in [4, 8] {
            let mut sum = [0; 4];
            let second = self.start + self.block + n;
            let ok = self.data.read(second, &mut first).and_then(|_| self.data.read(second + self.block, &mut sum)).is_ok();
            if ok && first_bytes(crc, first[0], self.block).to_le_bytes() == sum {
                return Ok(n);
            }
        }
        Err(damaged("the checksums of the first blocks are wrong"))
    }

    fn has(&self, b: u64) -> bool {
        self.bits.get((b / 64) as usize).is_some_and(|w| w >> (b % 64) & 1 != 0)
    }
    /// The number of used blocks before `b`.
    fn rank(&self, b: u64) -> u64 {
        let w = (b / 64) as usize;
        let Some(n) = self.before.get(w / GROUP) else { return self.used };
        let whole: u64 = self.bits[w / GROUP * GROUP..w.min(self.bits.len())].iter().map(|w| u64::from(w.count_ones())).sum();
        let part = self.bits.get(w).map_or(0, |x| (x & ((1u64 << (b % 64)) - 1)).count_ones());
        u64::from(*n) + whole + u64::from(part)
    }

    fn read_strip(&self, s: u64) -> io::Result<(Vec<u8>, Vec<u8>)> {
        let blocks = (self.used - s * self.strip).min(self.strip);
        let mut data = vec![0; (blocks * self.block + self.sum_size) as usize];
        let at = self.start + s * (self.strip * self.block + self.sum_size);
        self.data.read(at, &mut data)?;
        if (s + 1) * self.strip >= self.used {
            self.data.finish(at + data.len() as u64)?;
        }
        let sum = data.split_off((blocks * self.block) as usize);
        Ok((data, sum))
    }

    fn compare(&self, s: u64, data: &[u8], sum: &[u8], check: &mut Check) -> io::Result<()> {
        let wrong = || bad("the checksum of a block is wrong");
        if self.own || self.sum == Sum::None {
            let same = match self.sum {
                Sum::None => true,
                Sum::First => return Ok(()),
                Sum::Crc32 => crc32(!0, data).to_le_bytes() == *sum,
                Sum::Xxh64 => xxhash_rust::xxh64::xxh64(data, 0).to_le_bytes() == *sum,
                Sum::Xxh128 => xxhash_rust::xxh3::xxh3_128(data).to_le_bytes() == *sum,
            };
            return if same { Ok(()) } else { Err(wrong()) };
        }
        if check.wrong.is_some_and(|w| s >= w) {
            return Err(wrong());
        }
        // a sum over all blocks before: only a read in order can check it
        if s != check.next {
            return Ok(());
        }
        check.crc = match self.sum {
            Sum::First => first_bytes(check.crc, data[0], self.block),
            Sum::Crc32 => crc32(check.crc, data),
            _ => return Ok(()),
        };
        if check.crc.to_le_bytes() != sum[..4] {
            check.wrong = Some(s);
            return Err(wrong());
        }
        check.next += 1;
        Ok(())
    }

    fn strip(&self, s: u64) -> io::Result<Arc<Vec<u8>>> {
        let mut last = self.last.lock().map_err(|_| io::Error::other("lock"))?;
        if last.0 == s {
            return Ok(last.1.clone());
        }
        let mut check = self.check.lock().map_err(|_| io::Error::other("lock"))?;
        // threads ask for blocks a little out of order: the ones between come first
        if !self.own && self.sum != Sum::None && s > check.next && (s - check.next) * self.strip * self.block <= 16 << 20 {
            while check.next < s && check.wrong.is_none() {
                let n = check.next;
                let (data, sum) = self.read_strip(n)?;
                let _ = self.compare(n, &data, &sum, &mut check);
                if check.next == n {
                    break;
                }
            }
        }
        let (data, sum) = self.read_strip(s)?;
        self.compare(s, &data, &sum, &mut check)?;
        let data = Arc::new(data);
        *last = (s, data.clone());
        Ok(data)
    }

    /// True when a read can't check the data by itself.
    fn unchecked(&self) -> bool {
        self.sum == Sum::None || !self.own && matches!(self.sum, Sum::Xxh64 | Sum::Xxh128)
    }
}

impl Dev for Partclone {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        for (b, inside, out) in pieces(offset, buf, self.block) {
            if !self.has(b) {
                out.fill(0);
                continue;
            }
            let k = self.rank(b);
            let data = self.strip(k / self.strip)?;
            let from = (k % self.strip * self.block + inside) as usize;
            out.copy_from_slice(data.get(from..from + out.len()).ok_or_else(|| bad("a block is too short"))?);
        }
        Ok(())
    }
}

impl Image for Partclone {
    fn info(&self) -> Info {
        let meta = serde_json::json!({"fs": self.fs, "used": self.used * self.block, "checks": !self.unchecked()});
        Info { format: "partclone", kind: "dynamic", file_size: self.data.file_size(), parts: self.data.parts(), block: self.block as u32, meta, ..Default::default() }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let (from, to) = (offset / self.block, offset.saturating_add(length).div_ceil(self.block));
        (self.rank(from) == self.rank(to)).then_some(Hole::Unused)
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn the_names_of_split() {
        let next = |s: &str| super::after(s).unwrap_or_default();
        assert_eq!([next("aa"), next("az"), next("yz"), next("zaaa"), next("zyzz"), next("aaa"), next("azz")], ["ab", "ba", "zaaa", "zaab", "zzaaaa", "aab", "baa"]);
        assert_eq!(super::after("zzz"), None);
    }
}
