//! The file types that `find_files` can find without a file system. Each type has a mark at its start and a function that follows the structure
//! of the format to the end. The end comes from the structure, so a file with a damaged or a missing part does not come out.
use crate::dev::{read_bytes, Dev};
use crate::fs::{u16le, u32le, u64le, u8at};
use crate::job::Fail;

/// The bytes from the start of a file to the end of the free space around it.
pub struct Src<'a> {
    dev: &'a dyn Dev,
    start: u64,
    limit: u64,
    stop: &'a dyn Fn() -> bool,
    at: u64,
    have: Vec<u8>,
}

const WINDOW: u64 = 256 << 10;

impl<'a> Src<'a> {
    /// The caller proved that `start + limit` is on the device.
    pub fn new(dev: &'a dyn Dev, start: u64, limit: u64, stop: &'a dyn Fn() -> bool) -> Src<'a> {
        Src { dev, start, limit, stop, at: 0, have: Vec::new() }
    }
    fn load(&mut self, off: u64, n: usize) -> Option<()> {
        let end = off.checked_add(n as u64).filter(|e| *e <= self.limit)?;
        if off >= self.at && end <= self.at + self.have.len() as u64 {
            return Some(());
        }
        if (self.stop)() {
            return None;
        }
        let want = (n as u64).max(WINDOW).min(self.limit - off) as usize;
        let read = read_bytes(self.dev, self.start + off, want).or_else(|_| read_bytes(self.dev, self.start + off, n)).ok()?;
        (self.at, self.have) = (off, read);
        Some(())
    }
    /// `n` bytes at `off`. None: past the end, or the disk can't read them.
    fn get(&mut self, off: u64, n: usize) -> Option<&[u8]> {
        self.load(off, n)?;
        let from = (off - self.at) as usize;
        self.have.get(from..from + n)
    }
    /// The bytes from `off` that are in memory: one or more.
    fn some(&mut self, off: u64) -> Option<&[u8]> {
        self.load(off, 1)?;
        self.have.get((off - self.at) as usize..)
    }
    /// The next place of `what` from `off`, at most `most` bytes on.
    fn find(&mut self, off: u64, what: &[u8], most: u64) -> Option<u64> {
        let end = off.saturating_add(most);
        let mut at = off;
        while at < end {
            let have = self.some(at)?;
            if let Some(i) = have.windows(what.len()).position(|w| w == what) {
                return Some(at + i as u64);
            }
            let n = have.len() as u64;
            // the text can cross the end of this window
            at += if n >= what.len() as u64 { n - what.len() as u64 + 1 } else { return None };
            if at + what.len() as u64 > self.limit {
                return None;
            }
            self.load(at, what.len())?;
        }
        None
    }
}

type Measure = fn(&mut Src) -> Option<(u64, &'static str)>;

pub struct Type {
    pub name: &'static str,
    /// The endings that this type can have.
    ends: &'static [&'static str],
    pub mark: fn(&[u8]) -> bool,
    pub measure: Measure,
}

pub const TYPES: &[Type] = &[
    Type { name: "jpg", ends: &["jpg", "jpeg", "jpe"], mark: |b| b.starts_with(&[0xFF, 0xD8, 0xFF]) && u8at(b, 3) >= 0xC0, measure: jpeg },
    Type { name: "png", ends: &["png"], mark: |b| b.starts_with(b"\x89PNG\r\n\x1a\n"), measure: png },
    Type { name: "gif", ends: &["gif"], mark: |b| b.starts_with(b"GIF87a") || b.starts_with(b"GIF89a"), measure: gif },
    Type { name: "webp", ends: &["webp"], mark: |b| b.starts_with(b"RIFF") && b.get(8..12) == Some(b"WEBP"), measure: riff },
    Type { name: "mp4", ends: &["mp4", "mov", "m4v", "m4a", "3gp", "heic", "heif", "avif", "cr3"], mark: |b| b.get(4..8) == Some(b"ftyp") && b[0] == 0, measure: boxes },
    Type { name: "pdf", ends: &["pdf"], mark: |b| b.starts_with(b"%PDF-"), measure: pdf },
    Type {
        name: "zip",
        ends: &["zip", "docx", "xlsx", "pptx", "odt", "ods", "odp", "epub", "jar", "apk", "docm", "xlsm", "pptm"],
        mark: |b| b.starts_with(b"PK\x03\x04") || b.starts_with(b"PK\x05\x06"),
        measure: zip,
    },
    Type { name: "ole", ends: &["doc", "xls", "ppt", "msi", "msg"], mark: |b| b.starts_with(&[0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1]), measure: ole },
    Type { name: "mp3", ends: &["mp3"], mark: |b| b.starts_with(b"ID3") && u8at(b, 3) < 5 || mp3_frame(b).is_some(), measure: mp3 },
    Type { name: "flac", ends: &["flac"], mark: |b| b.starts_with(b"fLaC"), measure: flac },
    Type { name: "ogg", ends: &["ogg", "opus", "oga", "ogv"], mark: |b| b.starts_with(b"OggS\0\x02"), measure: ogg },
    Type { name: "wav", ends: &["wav"], mark: |b| b.starts_with(b"RIFF") && b.get(8..12) == Some(b"WAVE"), measure: riff },
    Type { name: "avi", ends: &["avi"], mark: |b| b.starts_with(b"RIFF") && b.get(8..12) == Some(b"AVI "), measure: riff },
    Type { name: "mkv", ends: &["mkv", "webm", "mka"], mark: |b| b.starts_with(&[0x1A, 0x45, 0xDF, 0xA3]), measure: matroska },
    Type { name: "sqlite", ends: &["sqlite", "db", "sqlite3", "db3"], mark: |b| b.starts_with(b"SQLite format 3\0"), measure: sqlite },
    Type { name: "7z", ends: &["7z"], mark: |b| b.starts_with(b"7z\xbc\xaf\x27\x1c"), measure: seven },
    Type { name: "rar", ends: &["rar"], mark: |b| b.starts_with(b"Rar!\x1a\x07"), measure: rar },
];

/// True when the bytes can be the start of a file with this ending. None: the ending has no known start.
pub fn starts(end: &str, b: &[u8]) -> Option<bool> {
    let end = end.to_ascii_lowercase();
    TYPES.iter().find(|t| t.ends.contains(&end.as_str())).map(|t| (t.mark)(b))
}

/// The types of a request, by a name or an ending. None or an empty list: all.
pub fn choose(names: Option<&[String]>) -> Result<Vec<&'static Type>, Fail> {
    let Some(names) = names.filter(|n| !n.is_empty()) else { return Ok(TYPES.iter().collect()) };
    if let Some(n) = names.iter().find(|n| !TYPES.iter().any(|t| t.name == n.as_str() || t.ends.contains(&n.as_str()))) {
        return Err(Fail::protocol(format!("Unknown file type: {n}.")));
    }
    Ok(TYPES.iter().filter(|t| names.iter().any(|n| t.name == n || t.ends.contains(&n.as_str()))).collect())
}

fn be16(b: &[u8], at: usize) -> u64 {
    u64::from(u16le(b, at).swap_bytes())
}
fn be32(b: &[u8], at: usize) -> u64 {
    u64::from(u32le(b, at).swap_bytes())
}
fn be64(b: &[u8], at: usize) -> u64 {
    u64le(b, at).swap_bytes()
}

fn jpeg(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut at = 2;
    let (mut frame, mut scan) = (false, false);
    loop {
        let b = s.get(at, 2)?;
        if b[0] != 0xFF {
            return None;
        }
        let kind = b[1];
        match kind {
            0xFF => {
                at += 1;
                continue;
            }
            0xD9 => return (frame && scan).then_some((at + 2, "jpg")),
            // markers without a length do not come here, and the reserved ones do not come at all
            0x00..=0xBF | 0xD0..=0xD8 => return None,
            _ => {}
        }
        let len = be16(s.get(at + 2, 2)?, 0);
        if len < 2 {
            return None;
        }
        if matches!(kind, 0xC0..=0xC3 | 0xC5..=0xC7 | 0xC9..=0xCB | 0xCD..=0xCF) {
            let f = s.get(at + 4, 6)?;
            if !matches!(f[0], 8 | 12) || be16(f, 3) == 0 || !(1..=4).contains(&f[5]) || len != 8 + 3 * u64::from(f[5]) {
                return None;
            }
            frame = true;
        }
        at += 2 + len;
        if kind != 0xDA {
            continue;
        }
        if !frame {
            return None;
        }
        scan = true;
        // the picture data has FF only before 00 or a restart mark
        loop {
            let have = s.some(at)?;
            let Some(i) = have.iter().position(|c| *c == 0xFF) else {
                at += have.len() as u64;
                continue;
            };
            at += i as u64;
            match s.get(at, 2)?[1] {
                0x00 | 0xD0..=0xD7 => at += 2,
                0xFF => at += 1,
                _ => break,
            }
        }
    }
}

/// The CRC-32 of a range, in pieces.
fn crc_of(s: &mut Src, mut at: u64, mut n: u64) -> Option<u32> {
    let mut h = Crc::new();
    while n > 0 {
        let have = s.some(at)?;
        let take = (have.len() as u64).min(n) as usize;
        h.add(&have[..take]);
        at += take as u64;
        n -= take as u64;
    }
    Some(h.end())
}

pub struct Crc(u32);
impl Crc {
    pub fn new() -> Crc {
        Crc(!0)
    }
    pub fn add(&mut self, b: &[u8]) {
        const TABLE: [u32; 256] = {
            let mut t = [0u32; 256];
            let mut i = 0;
            while i < 256 {
                let mut c = i as u32;
                let mut k = 0;
                while k < 8 {
                    c = if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 };
                    k += 1;
                }
                t[i] = c;
                i += 1;
            }
            t
        };
        self.0 = b.iter().fold(self.0, |c, b| TABLE[usize::from(c as u8 ^ b)] ^ (c >> 8));
    }
    pub fn end(&self) -> u32 {
        !self.0
    }
}
impl Default for Crc {
    fn default() -> Crc {
        Crc::new()
    }
}

fn png(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut at = 8;
    loop {
        let h = s.get(at, 8)?;
        let (len, kind) = (be32(h, 0), [h[4], h[5], h[6], h[7]]);
        if len > 1 << 31 || !kind.iter().all(u8::is_ascii_alphabetic) || (at == 8) != (&kind == b"IHDR") {
            return None;
        }
        let end = at + 8 + len;
        let want = be32(s.get(end, 4)?, 0) as u32;
        if crc_of(s, at + 4, len + 4)? != want {
            return None;
        }
        at = end + 4;
        if &kind == b"IEND" {
            return Some((at, "png"));
        }
    }
}

fn gif(s: &mut Src) -> Option<(u64, &'static str)> {
    let colours = |f: u8| if f & 0x80 != 0 { 3u64 << ((f & 7) + 1) } else { 0 };
    let h = s.get(6, 7)?;
    if u16le(h, 0) == 0 || u16le(h, 2) == 0 {
        return None;
    }
    let mut at = 13 + colours(h[4]);
    let mut pictures = 0;
    loop {
        let blocks = match s.get(at, 1)?[0] {
            0x3B => return (pictures > 0).then_some((at + 1, "gif")),
            0x21 => at + 2,
            0x2C => {
                pictures += 1;
                let flags = s.get(at + 9, 1)?[0];
                let data = at + 10 + colours(flags);
                if !(2..=11).contains(&s.get(data, 1)?[0]) {
                    return None;
                }
                data + 1
            }
            _ => return None,
        };
        at = blocks;
        loop {
            let n = u64::from(s.get(at, 1)?[0]);
            at += 1 + n;
            if n == 0 {
                break;
            }
        }
    }
}

fn riff(s: &mut Src) -> Option<(u64, &'static str)> {
    let h = s.get(0, 12)?;
    let form = [h[8], h[9], h[10], h[11]];
    let (mut at, mut end) = (12, 8 + u64::from(u32le(h, 4)));
    let mut seen = 0;
    loop {
        // each chunk must end inside the file
        while at + 8 <= end {
            let c = s.get(at, 8)?;
            if !c[..4].iter().all(|b| (0x20..0x7F).contains(b)) {
                return None;
            }
            let next = at + 8 + u64::from(u32le(c, 4));
            if next > end {
                return None;
            }
            seen += match (&form, &c[..4]) {
                (b"WAVE", b"fmt ") | (b"WAVE", b"data") => 1,
                (b"AVI ", b"LIST") => 1,
                (b"WEBP", b"VP8 " | b"VP8L" | b"VP8X" | b"ALPH" | b"ANMF") => 2,
                (b"AVIX", _) => 1,
                _ => 0,
            };
            // an odd length has one more byte
            at = next + (next & 1);
        }
        // a large AVI goes on in more parts
        let more = if &form == b"AVI " { s.get(end, 12).filter(|b| b.starts_with(b"RIFF") && &b[8..12] == b"AVIX").map(|b| u64::from(u32le(b, 4))) } else { None };
        match more {
            Some(n) => (at, end) = (end + 12, end + 8 + n),
            None => break,
        }
    }
    s.get(end.checked_sub(1)?, 1)?;
    let name = match &form {
        b"WAVE" => "wav",
        b"AVI " => "avi",
        _ => "webp",
    };
    (seen >= 2).then_some((end, name))
}

/// MP4, MOV, HEIC and others: boxes with a length and a type.
fn boxes(s: &mut Src) -> Option<(u64, &'static str)> {
    const KNOWN: [&[u8; 4]; 16] = [b"ftyp", b"moov", b"mdat", b"free", b"skip", b"wide", b"uuid", b"meta", b"moof", b"mfra", b"sidx", b"styp", b"udta", b"pnot", b"ssix", b"prft"];
    let brand = s.get(8, 4)?.to_vec();
    let mut at = 0;
    let (mut index, mut data) = (false, false);
    while let Some(h) = s.get(at, 8).map(<[u8]>::to_vec) {
        let Some(kind) = KNOWN.iter().find(|k| h[4..8] == k[..]) else { break };
        let len = match be32(&h, 0) {
            1 => be64(s.get(at + 8, 8)?, 0),
            n => n,
        };
        // a box to the end of the file has no end here
        if len < 8 || (at > 0 && *kind == b"ftyp") {
            break;
        }
        let end = at.checked_add(len)?;
        s.get(end - 1, 1)?;
        index |= matches!(*kind, b"moov" | b"meta" | b"moof");
        data |= matches!(*kind, b"mdat" | b"moof");
        at = end;
    }
    let name = match &brand[..] {
        b"qt  " => "mov",
        b"M4A " | b"M4B " => "m4a",
        b"heic" | b"heix" | b"heim" | b"heis" | b"hevc" | b"mif1" | b"msf1" => "heic",
        b"avif" | b"avis" => "avif",
        b"crx " => "cr3",
        b"M4V " => "m4v",
        b if b.starts_with(b"3g") => "3gp",
        _ => "mp4",
    };
    (index && data).then_some((at, name))
}

fn pdf(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut end = None;
    let mut at = 8;
    // each save adds a part with its own end
    while let Some(p) = s.find(at, b"%%EOF", 2 << 30) {
        at = p + 5;
        // the text before it names the place of the table
        let from = p.saturating_sub(64);
        let tail = s.get(from, (p - from) as usize)?;
        let digits = tail.windows(9).rposition(|w| w == b"startxref").map(|i| &tail[i + 9..]).unwrap_or_default();
        let number = digits.iter().skip_while(|c| c.is_ascii_whitespace()).take_while(|c| c.is_ascii_digit()).fold(0u64, |n, c| n.saturating_mul(10).saturating_add(u64::from(c - b'0')));
        let mut stop = p + 5;
        for _ in 0..2 {
            if s.get(stop, 1).is_some_and(|b| matches!(b[0], b'\r' | b'\n')) {
                stop += 1;
            }
        }
        if number > 0 && number < p {
            let t = s.get(number, 20.min((p - number) as usize))?;
            let table = t.starts_with(b"xref") || (t[0].is_ascii_digit() && t.windows(3).any(|w| w == b"obj"));
            if !table {
                return end.map(|e| (e, "pdf"));
            }
            end = Some(stop);
        } else if number >= p {
            // the first part of a file for the web names a table that comes later
            return end.map(|e| (e, "pdf"));
        }
        // more objects or another table follow
        let next = s.get(stop, 1).map_or(0, |b| b[0]);
        if !next.is_ascii_digit() && next != b'%' && next != b'x' {
            break;
        }
    }
    end.map(|e| (e, "pdf"))
}

fn zip(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut at = 0u64;
    let mut names: Vec<String> = Vec::new();
    let mut files = 0u64;
    let mut mime = String::new();
    // the files
    loop {
        let sign = u32le(s.get(at, 4)?, 0);
        if sign != 0x0403_4B50 {
            break;
        }
        let h = s.get(at, 30)?;
        let (flags, method, packed, n, x) = (u16le(h, 6), u16le(h, 8), u64::from(u32le(h, 18)), usize::from(u16le(h, 26)), usize::from(u16le(h, 28)));
        if n == 0 || n > 4096 {
            return None;
        }
        let rest = s.get(at + 30, n + x)?.to_vec();
        let name = String::from_utf8_lossy(&rest[..n]).into_owned();
        let data = at + 30 + (n + x) as u64;
        let mut size = packed;
        if packed == 0xFFFF_FFFF {
            // the length of a large file is in the extra field 1, after the full length
            let mut e = &rest[n..];
            size = 0;
            while e.len() >= 4 {
                let len = usize::from(u16le(e, 2));
                if u16le(e, 0) == 1 {
                    size = u64le(e, 12);
                    break;
                }
                e = e.get(4 + len..)?;
            }
        }
        at = if flags & 8 != 0 && packed == 0 {
            // the length comes after the data: a mark with the right length is the end
            let mut from = data;
            loop {
                let p = s.find(from, b"PK", 4 << 30)?;
                let b = s.get(p, 24).map(<[u8]>::to_vec).unwrap_or_default();
                let n = p - data;
                if b.starts_with(b"PK\x07\x08") && u64::from(u32le(&b, 8)) == n {
                    break p + 16;
                }
                if b.starts_with(b"PK\x07\x08") && u64le(&b, 8) == n {
                    break p + 24;
                }
                if (b.starts_with(b"PK\x03\x04") || b.starts_with(b"PK\x01\x02")) && n >= 12 && u64::from(u32le(s.get(p - 8, 4)?, 0)) == n - 12 {
                    break p;
                }
                from = p + 2;
            }
        } else {
            data.checked_add(size)?
        };
        if name == "mimetype" && method == 0 && size < 100 {
            mime = String::from_utf8_lossy(s.get(data, size as usize)?).into_owned();
        }
        files += 1;
        if names.len() < 64 {
            names.push(name);
        }
    }
    // the list of the files
    let list = at;
    let mut count = 0u64;
    while s.get(at, 4)? == b"PK\x01\x02" {
        let h = s.get(at, 46)?;
        at += 46 + u64::from(u16le(h, 28)) + u64::from(u16le(h, 30)) + u64::from(u16le(h, 32));
        count += 1;
    }
    if count != files {
        return None;
    }
    let list_len = at - list;
    if s.get(at, 4)? == b"PK\x06\x06" {
        at += 12 + u64le(s.get(at, 12)?, 4).min(1 << 20);
        if s.get(at, 4)? != b"PK\x06\x07" {
            return None;
        }
        at += 20;
    }
    let e = s.get(at, 22)?;
    let small = |v: u64, most: u64, is: u64| v == is || v == most;
    if !e.starts_with(b"PK\x05\x06") || !small(u64::from(u16le(e, 10)), 0xFFFF, count) || !small(u64::from(u32le(e, 12)), 0xFFFF_FFFF, list_len) || !small(u64::from(u32le(e, 16)), 0xFFFF_FFFF, list) {
        return None;
    }
    let end = at + 22 + u64::from(u16le(e, 20));
    s.get(end - 1, 1)?;
    let has = |p: &str| names.iter().any(|n| n.starts_with(p));
    let name = if has("[Content_Types].xml") {
        if has("word/") {
            "docx"
        } else if has("xl/") {
            "xlsx"
        } else if has("ppt/") {
            "pptx"
        } else {
            "zip"
        }
    } else if mime.starts_with("application/epub") {
        "epub"
    } else if mime.contains("opendocument.text") {
        "odt"
    } else if mime.contains("opendocument.spreadsheet") {
        "ods"
    } else if mime.contains("opendocument.presentation") {
        "odp"
    } else if has("AndroidManifest.xml") {
        "apk"
    } else if has("META-INF/MANIFEST.MF") {
        "jar"
    } else {
        "zip"
    };
    Some((end, name))
}

/// The old Office files: a small file system with sectors and a FAT.
fn ole(s: &mut Src) -> Option<(u64, &'static str)> {
    let h = s.get(0, 512)?.to_vec();
    let shift = u16le(&h, 30);
    if !matches!(shift, 9 | 12) || u16le(&h, 28) != 0xFFFE {
        return None;
    }
    let size = 1u64 << shift;
    let place = |n: u32| (u64::from(n) + 1) * size;
    let count = u32le(&h, 44) as usize;
    if count == 0 || count as u64 > s.limit / size {
        return None;
    }
    let mut fats: Vec<u32> = (0..109).map(|i| u32le(&h, 76 + i * 4)).filter(|n| *n < 0xFFFF_FFFA).collect();
    let mut next = u32le(&h, 68);
    let mut left = u32le(&h, 72).min(1 << 16);
    while next < 0xFFFF_FFFA && left > 0 && fats.len() < count {
        let b = s.get(place(next), size as usize)?.to_vec();
        let n = size as usize / 4 - 1;
        fats.extend((0..n).map(|i| u32le(&b, i * 4)).filter(|n| *n < 0xFFFF_FFFA));
        next = u32le(&b, n * 4);
        left -= 1;
    }
    fats.truncate(count);
    // a damaged list can be a circle that names the same sectors again and again
    let mut each = fats.clone();
    each.sort_unstable();
    each.dedup();
    if each.len() < count {
        return None;
    }
    let mut last = 0u64;
    for (i, f) in fats.iter().enumerate() {
        let b = s.get(place(*f), size as usize)?;
        if let Some(j) = (0..size as usize / 4).rev().find(|j| u32le(b, j * 4) != 0xFFFF_FFFF) {
            last = i as u64 * (size / 4) + j as u64;
        }
    }
    let end = (last + 2) * size;
    s.get(end - 1, 1)?;
    // the first sector of the folder has the names of the first streams
    let names = s.get(place(u32le(&h, 48)), size as usize)?.to_vec();
    let has = |t: &str| {
        let t: Vec<u8> = t.encode_utf16().flat_map(u16::to_le_bytes).collect();
        names.windows(t.len()).any(|w| w == t)
    };
    if !has("Root Entry") {
        return None;
    }
    let name = if has("WordDocument") {
        "doc"
    } else if has("Workbook") || has("Book") {
        "xls"
    } else if has("PowerPoint") || has("Current User") {
        "ppt"
    } else {
        "ole"
    };
    Some((end, name))
}

/// The length of an MP3 frame and the values that all frames of a file share.
fn mp3_frame(b: &[u8]) -> Option<(u64, [u8; 2])> {
    const V1: [u64; 15] = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320];
    const V2: [u64; 15] = [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160];
    if b.len() < 4 || b[0] != 0xFF || b[1] & 0xE6 != 0xE2 {
        return None;
    }
    let (version, rate, sample) = (b[1] >> 3 & 3, usize::from(b[2] >> 4), usize::from(b[2] >> 2 & 3));
    if version == 1 || rate == 0 || rate == 15 || sample == 3 || b[3] & 3 == 2 {
        return None;
    }
    let hz = [44100u64, 48000, 32000][sample] >> [2, 0, 1, 0][usize::from(version)];
    let (bits, each) = if version == 3 { (V1[rate], 144) } else { (V2[rate], 72) };
    Some((each * bits * 1000 / hz + u64::from(b[2] >> 1 & 1), [b[1] & 0xFE, b[2] & 0x0C]))
}

fn mp3(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut at = 0;
    let mut least = 64;
    let h = s.get(0, 10)?;
    if h.starts_with(b"ID3") {
        if h[6..10].iter().any(|b| b & 0x80 != 0) {
            return None;
        }
        at = 10 + h[6..10].iter().fold(0u64, |n, b| n << 7 | u64::from(*b)) + if h[5] & 0x10 != 0 { 10 } else { 0 };
        least = 8;
        // some programs leave zeros after the tag
        let zeros = s.some(at)?.iter().take(8192).take_while(|b| **b == 0).count();
        at += zeros as u64;
    }
    let mut same = None;
    let mut frames = 0;
    while let Some((len, values)) = s.get(at, 4).and_then(mp3_frame) {
        if same.is_some_and(|v| v != values) || s.get(at + len - 1, 1).is_none() {
            break;
        }
        same = Some(values);
        at += len;
        frames += 1;
    }
    if frames < least {
        return None;
    }
    if s.get(at, 3).is_some_and(|b| b == b"TAG") {
        s.get(at + 127, 1)?;
        at += 128;
    }
    Some((at, "mp3"))
}

fn crc8(b: &[u8]) -> u8 {
    b.iter().fold(0u8, |c, b| (0..8).fold(c ^ b, |c, _| if c & 0x80 != 0 { c << 1 ^ 7 } else { c << 1 }))
}
fn crc16(c: u16, b: u8) -> u16 {
    (0..8).fold(c ^ u16::from(b) << 8, |c, _| if c & 0x8000 != 0 { c << 1 ^ 0x8005 } else { c << 1 })
}

/// The header of a FLAC frame: its length, the number of the frame or sample, and the samples in it.
fn flac_frame(b: &[u8]) -> Option<(usize, u64, u64)> {
    if b.len() < 16 || b[0] != 0xFF || b[1] & 0xFE != 0xF8 || b[3] & 1 != 0 || b[2] >> 4 == 0 || b[2] & 15 == 15 {
        return None;
    }
    // the number has the form of UTF-8 with up to 7 bytes
    let ones = b[4].leading_ones() as usize;
    if ones == 1 || ones == 8 {
        return None;
    }
    let n = ones.max(1);
    let mut value = u64::from(b[4]) & if ones == 0 { 0x7F } else { (1u64 << (7 - ones.min(7))) - 1 };
    for c in &b[5..4 + n] {
        if c & 0xC0 != 0x80 {
            return None;
        }
        value = value << 6 | u64::from(c & 0x3F);
    }
    let mut at = 4 + n;
    let samples = match b[2] >> 4 {
        1 => 192,
        k @ 2..=5 => 576 << (k - 2),
        6 => {
            at += 1;
            u64::from(b[at - 1]) + 1
        }
        7 => {
            at += 2;
            be16(b, at - 2) + 1
        }
        k => 256 << (k - 8),
    };
    at += match b[2] & 15 {
        12 => 1,
        13 | 14 => 2,
        _ => 0,
    };
    (at < b.len() && crc8(&b[..at]) == b[at]).then_some((at + 1, value, samples))
}

fn flac(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut at = 4;
    let (mut total, mut least, mut most) = (0u64, 0u64, 0u64);
    loop {
        let h = s.get(at, 4)?;
        let (kind, last, len) = (h[0] & 0x7F, h[0] & 0x80 != 0, be32(h, 0) & 0xFF_FFFF);
        if (at == 4) != (kind == 0) || kind == 127 || (kind == 0 && len != 34) {
            return None;
        }
        if kind == 0 {
            let i = s.get(at + 4, 34)?;
            (least, most) = (be32(i, 3) & 0xFF_FFFF, be32(i, 6) & 0xFF_FFFF);
            total = be64(i, 10) & 0xF_FFFF_FFFF;
        }
        at += 4 + len;
        if last {
            break;
        }
    }
    if total == 0 {
        return None;
    }
    let mut done = 0;
    let first = s.get(at, 16)?;
    let fixed = first[1] & 1 == 0;
    let block = flac_frame(first)?.2;
    let mut number = 0;
    while done < total {
        let (head, n, samples) = flac_frame(s.get(at, 16)?)?;
        if n != if fixed { number } else { done } {
            return None;
        }
        done += samples;
        number += 1;
        // the CRC of a whole frame with its own CRC is 0
        let mut crc = 0u16;
        let mut off = 0u64;
        let mut hit = None;
        let limit = if most > 0 { most } else { 1 << 24 };
        while off < limit {
            let Some(b) = s.get(at + off, 1) else { break };
            crc = crc16(crc, b[0]);
            off += 1;
            if crc != 0 || off < head as u64 + 2 || off < least {
                continue;
            }
            // the next frame must follow. After the last one, zeros to the end of the sector are the best sign.
            let good = if done < total {
                s.get(at + off, 16).and_then(flac_frame).is_some_and(|f| f.1 == if fixed { number } else { done })
            } else {
                let gap = ((at + off).next_multiple_of(512) - at - off) as usize;
                s.get(at + off, gap).is_none_or(|b| b.iter().all(|c| *c == 0))
            };
            if good {
                hit = Some(off);
                break;
            }
            if done >= total && hit.is_none() {
                hit = Some(off);
            }
        }
        at += hit?;
    }
    (block > 0).then_some((at, "flac"))
}

fn ogg(s: &mut Src) -> Option<(u64, &'static str)> {
    let mut at = 0;
    let mut pages = 0;
    let head = s.get(28, 36)?.to_vec();
    let mut ended = false;
    while let Some(h) = s.get(at, 27).filter(|h| h.starts_with(b"OggS\0")).map(<[u8]>::to_vec) {
        let n = usize::from(h[26]);
        let Some(len) = s.get(at + 27, n).map(|t| t.iter().map(|b| u64::from(*b)).sum::<u64>()) else { break };
        let end = at + 27 + n as u64 + len;
        if s.get(end - 1, 1).is_none() {
            break;
        }
        at = end;
        pages += 1;
        ended = h[5] & 4 != 0;
    }
    let name = if head.starts_with(b"OpusHead") {
        "opus"
    } else if head.starts_with(b"\x80theora") {
        "ogv"
    } else {
        "ogg"
    };
    (pages >= 2 && ended).then_some((at, name))
}

/// A number of EBML: its length and its value. All ones: not known.
fn vint(b: &[u8]) -> Option<(usize, u64)> {
    let n = u8at(b, 0).leading_zeros() as usize + 1;
    if n > 8 || b.len() < n {
        return None;
    }
    let v = b[1..n].iter().fold(u64::from(b[0]) & ((1u64 << (8 - n)) - 1), |v, c| v << 8 | u64::from(*c));
    (v != (1u64 << (7 * n)) - 1).then_some((n, v))
}

fn matroska(s: &mut Src) -> Option<(u64, &'static str)> {
    let (n, len) = vint(s.get(4, 8)?)?;
    if len > 1024 {
        return None;
    }
    let webm = s.get(4 + n as u64, len as usize)?.windows(4).any(|w| w == b"webm");
    let mut at = 4 + n as u64 + len;
    if s.get(at, 4)? != [0x18, 0x53, 0x80, 0x67] {
        return None;
    }
    let (n, len) = vint(s.get(at + 4, 8)?)?;
    at += 4 + n as u64;
    let first = s.get(at, 4)?;
    if !(matches!(first, [0x11, 0x4D, 0x9B, 0x74] | [0x15, 0x49, 0xA9, 0x66] | [0x16, 0x54, 0xAE, 0x6B]) || matches!(first[0], 0xEC | 0xBF)) {
        return None;
    }
    let end = at.checked_add(len)?;
    s.get(end - 1, 1)?;
    Some((end, if webm { "webm" } else { "mkv" }))
}

fn sqlite(s: &mut Src) -> Option<(u64, &'static str)> {
    let h = s.get(0, 101)?;
    let page = match be16(h, 16) {
        1 => 65536,
        n => n,
    };
    let pages = be32(h, 28);
    // the number of pages counts only when the program that wrote it also wrote the change counter
    let good = page >= 512 && page.is_power_of_two() && pages > 0 && be32(h, 24) == be32(h, 92) && h[21..24] == [64, 32, 32] && matches!(h[100], 2 | 5 | 10 | 13);
    let end = page * pages;
    if !good {
        return None;
    }
    s.get(end - 1, 1)?;
    Some((end, "sqlite"))
}

fn seven(s: &mut Src) -> Option<(u64, &'static str)> {
    let h = s.get(0, 32)?.to_vec();
    if crate::table::crc32(&h[12..32]) != u32le(&h, 8) {
        return None;
    }
    let (off, len) = (u64le(&h, 12), u64le(&h, 20));
    let from = off.checked_add(32)?;
    let end = from.checked_add(len)?;
    if len == 0 || len > 1 << 30 {
        return None;
    }
    (crc_of(s, from, len)? == u32le(&h, 28)).then_some((end, "7z"))
}

fn rar(s: &mut Src) -> Option<(u64, &'static str)> {
    let five = s.get(0, 8)?[6] == 1;
    let mut at = if five { 8 } else { 7 };
    let mut files = 0;
    // RAR 3 and 4 always write an end block
    let mut needs_end = five;
    loop {
        if five {
            // the last block can be shorter than the largest head
            let n = s.limit.checked_sub(at)?.min(12) as usize;
            let h = s.get(at, n.max(7)).map(<[u8]>::to_vec)?;
            let number = |b: &[u8]| -> Option<(usize, u64)> {
                let n = b.iter().take(10).position(|c| c & 0x80 == 0)? + 1;
                Some((n, b[..n].iter().rev().fold(0u64, |v, c| v << 7 | u64::from(c & 0x7F))))
            };
            let (n, size) = number(&h[4..])?;
            if size == 0 || size > 2 << 20 {
                return None;
            }
            let b = s.get(at + 4, n + size as usize)?.to_vec();
            if crate::table::crc32(&b) != u32le(&h, 0) {
                return None;
            }
            let mut v = Vec::new();
            let mut i = n;
            while v.len() < 4 && i < b.len() {
                let (n, x) = number(&b[i..])?;
                v.push(x);
                i += n;
            }
            let (kind, flags) = (*v.first()?, *v.get(1)?);
            let data = if flags & 2 != 0 { *v.get(if flags & 1 != 0 { 3 } else { 2 })? } else { 0 };
            at = (at + 4 + n as u64 + size).checked_add(data)?;
            s.get(at - 1, 1)?;
            files += u64::from(kind == 2);
            if kind == 5 {
                needs_end = false;
                break;
            }
            continue;
        }
        let Some(h) = s.get(at, 7).map(<[u8]>::to_vec) else { break };
        let (kind, flags, size) = (h[2], u16le(&h, 3), usize::from(u16le(&h, 5)));
        if !(0x72..=0x7B).contains(&kind) || size < 7 {
            break;
        }
        let b = s.get(at, size)?.to_vec();
        // the CRC of a comment or a volume mark has other rules: only the main types must be right
        if matches!(kind, 0x73 | 0x74 | 0x7B) && crate::table::crc32(&b[2..]) as u16 != u16le(&b, 0) {
            break;
        }
        let mut data = if flags & 0x8000 != 0 || kind == 0x74 { u64::from(u32le(&b, 7)) } else { 0 };
        if kind == 0x74 && flags & 0x100 != 0 {
            data |= u64::from(u32le(&b, 32)) << 32;
        }
        let end = (at + size as u64).checked_add(data)?;
        s.get(end - 1, 1)?;
        at = end;
        files += u64::from(kind == 0x74);
        needs_end |= kind == 0x74 && u8at(&b, 24) >= 29;
        if kind == 0x7B {
            needs_end = false;
            break;
        }
    }
    (files > 0 && !needs_end).then_some((at, "rar"))
}
