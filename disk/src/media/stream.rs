//! The file that a stick gets: an ISO or raw image as it is, or packed as `.xz`, `.gz`, `.zst` or `.zip` with one image. A packed image is
//! read only from its start to its end. The file stays open, and on Windows no program can change it meanwhile.
use std::fs::File;
use std::io::{self, BufReader, Read};
use std::path::Path;
use std::sync::Arc;

use crate::dev::{read_exact_at, Dev};
use crate::fs::{u16le, u32le, u64le};
use crate::job::Fail;

/// The most memory of a decoder in KiB. `xz -9` needs 65 MiB.
const MOST_MEMORY: u32 = 1 << 20;
const MOST_INDEX: u64 = 64 << 20;
/// The zeros behind the streams of a .xz file.
const MOST_ZEROS: u64 = 1 << 20;

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Pack {
    None,
    Xz,
    Gz,
    Zst,
    /// The place of the packed bytes, their length, the CRC-32 of the image, and true for deflate.
    Zip { at: u64, packed: u64, crc: u32, deflate: bool },
}
impl Pack {
    pub fn name(self) -> &'static str {
        match self {
            Pack::None => "none",
            Pack::Xz => "xz",
            Pack::Gz => "gz",
            Pack::Zst => "zst",
            Pack::Zip { .. } => "zip",
        }
    }
}

pub struct Stream {
    file: Arc<File>,
    pub file_size: u64,
    /// Unix ms. 0: not known.
    pub changed: u64,
    pub pack: Pack,
    /// The size of the image when the file tells it.
    told: Option<u64>,
}

fn damaged(what: &str) -> Fail {
    Fail::new("damaged", format!("The file is damaged: {what}."))
}

/// An error of a decoder: bad data is damage, and the other errors come from the disk with the file.
pub fn read_fail(e: io::Error) -> Fail {
    match e.kind() {
        io::ErrorKind::InvalidData | io::ErrorKind::InvalidInput | io::ErrorKind::UnexpectedEof => damaged("it can't be unpacked"),
        io::ErrorKind::OutOfMemory => Fail::unsupported("Unpacking this file needs too much memory."),
        _ if e.raw_os_error().is_none() => damaged("it can't be unpacked"),
        _ => Fail::new("read", format!("The file can't be read: {e}")),
    }
}

#[cfg(windows)]
fn open_file(path: &Path) -> io::Result<File> {
    use std::os::windows::fs::OpenOptionsExt;
    // FILE_SHARE_READ: no program can change or delete the file while the job works
    std::fs::OpenOptions::new().read(true).share_mode(1).open(path)
}
#[cfg(not(windows))]
fn open_file(path: &Path) -> io::Result<File> {
    File::open(path)
}

/// A range of the file as a stream.
struct Range {
    file: Arc<File>,
    at: u64,
    end: u64,
}
impl Read for Range {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = (self.end - self.at).min(buf.len() as u64) as usize;
        read_exact_at(&self.file, self.at, &mut buf[..n])?;
        self.at += n as u64;
        Ok(n)
    }
}

/// Compares the CRC-32 of a stream at its end.
struct Summed<R> {
    from: R,
    crc: flate2::Crc,
    want: u32,
}
impl<R: Read> Read for Summed<R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = self.from.read(buf)?;
        self.crc.update(&buf[..n]);
        if n == 0 && !buf.is_empty() && self.crc.sum() != self.want {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "the checksum is wrong"));
        }
        Ok(n)
    }
}

/// An image that is not packed, as a device. The readers take each offset.
struct Raw {
    file: Arc<File>,
    size: u64,
}
impl Dev for Raw {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        read_exact_at(&self.file, offset, buf)
    }
}

/// The first bytes of an image. A read behind them is an error.
pub struct Start {
    pub data: Vec<u8>,
    pub size: u64,
}
impl Dev for Start {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let from = usize::try_from(offset).ok().and_then(|o| self.data.get(o..o.checked_add(buf.len())?));
        buf.copy_from_slice(from.ok_or_else(|| io::Error::other("this part of the image is still packed"))?);
        Ok(())
    }
}

/// Fills as much of `buf` as the stream has.
pub fn fill(from: &mut dyn Read, buf: &mut [u8]) -> io::Result<usize> {
    let mut n = 0;
    while n < buf.len() {
        match from.read(&mut buf[n..]) {
            Ok(0) => break,
            Ok(k) => n += k,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(n)
}

impl Stream {
    pub fn open(path: &Path) -> Result<Stream, Fail> {
        let file = open_file(path).map_err(|e| {
            if cfg!(windows) && e.raw_os_error() == Some(32) {
                return Fail::new("locked", "Another program still writes to this file.");
            }
            e.into()
        })?;
        let meta = file.metadata()?;
        if !meta.is_file() {
            return Err(Fail::protocol("The source isn't a file."));
        }
        let changed = meta.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_millis() as u64);
        let mut s = Stream { file: Arc::new(file), file_size: meta.len(), changed, pack: Pack::None, told: None };
        let mut head = vec![0; s.file_size.min(512) as usize];
        read_exact_at(&s.file, 0, &mut head)?;
        let packed = |why: &str| Err(Fail::unsupported(format!("Conqueror can't unpack this file{why}")));
        match &head[..] {
            h if h.starts_with(b"\xFD7zXZ\0") => {
                s.pack = Pack::Xz;
                s.told = Some(s.xz_size()?);
            }
            h if h.starts_with(&[0x1F, 0x8B]) => s.pack = Pack::Gz,
            // pzstd puts a frame with sizes before the first frame with data
            h if h.starts_with(&[0x28, 0xB5, 0x2F, 0xFD]) || h.len() > 4 && h[0] & 0xF0 == 0x50 && h[1..4] == [0x2A, 0x4D, 0x18] => s.pack = Pack::Zst,
            h if h.starts_with(b"PK\x03\x04") => s.zip()?,
            h if h.starts_with(b"BZh") || h.starts_with(b"7z\xBC\xAF\x27\x1C") || h.starts_with(b"Rar!") => return packed(". Unpack it first."),
            h if h.starts_with(crate::image::cqimg::MAGIC) || h.starts_with(b"vhdxfile") || h.starts_with(b"KDMV") || h.starts_with(b"QFI\xfb") || h.starts_with(b"conectix") || h.starts_with(crate::image::ewf::MAGIC) || crate::image::vdi::is(h) => {
                return Err(Fail::unsupported("This is an image of a disk or a virtual disk. Use Restore for it."));
            }
            _ => s.told = Some(s.file_size),
        }
        Ok(s)
    }

    fn vec(&self, at: u64, len: u64) -> Result<Vec<u8>, Fail> {
        at.checked_add(len).filter(|e| *e <= self.file_size && len <= MOST_INDEX).ok_or_else(|| damaged("it ends too early"))?;
        let mut b = vec![0; len as usize];
        read_exact_at(&self.file, at, &mut b)?;
        Ok(b)
    }

    /// The sum of the sizes in the index of each stream, from the end of the file to its start.
    fn xz_size(&self) -> Result<u64, Fail> {
        let bad = || damaged("the index of the .xz file is wrong");
        let mut end = self.file_size;
        let (mut total, mut zeros) = (0u64, 0);
        while end > 0 {
            let foot = self.vec(end.checked_sub(12).ok_or_else(bad)?, 12)?;
            if foot[8..] == [0; 4] {
                // the padding behind a stream has whole groups of 4 zeros. Without a limit, a long row of zeros takes hours
                end -= 4;
                zeros += 4;
                if zeros > MOST_ZEROS {
                    return Err(damaged("it ends with zeros"));
                }
                continue;
            }
            if &foot[10..] != b"YZ" {
                return Err(bad());
            }
            let len = (u64::from(u32le(&foot, 4)) + 1) * 4;
            let at = (end - 12).checked_sub(len).ok_or_else(bad)?;
            let index = self.vec(at, len)?;
            let mut place = 1;
            let mut number = || -> Option<u64> {
                let mut n = 0u64;
                for i in 0..9 {
                    let b = *index.get(place)?;
                    place += 1;
                    n |= u64::from(b & 0x7F) << (7 * i);
                    if b & 0x80 == 0 {
                        return Some(n);
                    }
                }
                None
            };
            let mut packed = 0u64;
            for _ in 0..number().filter(|_| index[0] == 0).ok_or_else(bad)? {
                let (stored, size) = (number().ok_or_else(bad)?, number().ok_or_else(bad)?);
                packed = packed.checked_add(stored.checked_next_multiple_of(4).ok_or_else(bad)?).ok_or_else(bad)?;
                total = total.checked_add(size).ok_or_else(bad)?;
            }
            end = at.checked_sub(packed).and_then(|n| n.checked_sub(12)).ok_or_else(bad)?;
        }
        Ok(total)
    }

    /// The one image in a ZIP archive.
    fn zip(&mut self) -> Result<(), Fail> {
        let bad = || damaged("the list of the ZIP archive is wrong");
        let n = self.file_size.min(65_557);
        let base = self.file_size - n;
        let tail = self.vec(base, n)?;
        let at = tail.windows(4).rposition(|w| w == b"PK\x05\x06").filter(|a| a + 22 <= tail.len()).ok_or_else(bad)?;
        let e = &tail[at..];
        let (mut count, mut len, mut list) = (u64::from(u16le(e, 10)), u64::from(u32le(e, 12)), u64::from(u32le(e, 16)));
        if count == 0xFFFF || len == 0xFFFF_FFFF || list == 0xFFFF_FFFF {
            let l = at.checked_sub(20).map(|a| &tail[a..a + 20]).filter(|l| l.starts_with(b"PK\x06\x07")).ok_or_else(bad)?;
            let e = self.vec(u64le(l, 8), 56)?;
            if !e.starts_with(b"PK\x06\x06") {
                return Err(bad());
            }
            (count, len, list) = (u64le(&e, 32), u64le(&e, 40), u64le(&e, 48));
        }
        let data = self.vec(list, len)?;
        let mut at = 0;
        let mut found = Vec::new();
        for _ in 0..count.min(1 << 20) {
            let h = data.get(at..at + 46).filter(|h| h.starts_with(b"PK\x01\x02")).ok_or_else(bad)?;
            let (name, extra, note) = (usize::from(u16le(h, 28)), usize::from(u16le(h, 30)), usize::from(u16le(h, 32)));
            let text = String::from_utf8_lossy(data.get(at + 46..at + 46 + name).ok_or_else(bad)?).to_ascii_lowercase();
            let more = data.get(at + 46 + name..at + 46 + name + extra).ok_or_else(bad)?;
            if [".img", ".iso", ".raw", ".dd", ".wic", ".bin"].iter().any(|e| text.ends_with(e)) && !text.starts_with("__macosx/") {
                let (mut size, mut packed, mut place) = (u64::from(u32le(h, 24)), u64::from(u32le(h, 20)), u64::from(u32le(h, 42)));
                let mut x = more;
                while x.len() >= 4 {
                    let n = usize::from(u16le(x, 2));
                    let body = x.get(4..4 + n).ok_or_else(bad)?;
                    if u16le(x, 0) == 1 {
                        let mut o = 0;
                        for v in [&mut size, &mut packed, &mut place] {
                            if *v == 0xFFFF_FFFF {
                                *v = body.get(o..o + 8).map(|b| u64le(b, 0)).ok_or_else(bad)?;
                                o += 8;
                            }
                        }
                    }
                    x = &x[4 + n..];
                }
                found.push((u16le(h, 8), u16le(h, 10), u32le(h, 16), size, packed, place));
            }
            at += 46 + name + extra + note;
        }
        let [(flags, method, crc, size, packed, place)] = found[..] else {
            return Err(Fail::unsupported("The ZIP archive doesn't have exactly one image. Unpack it first."));
        };
        if flags & 1 != 0 || !matches!(method, 0 | 8) {
            return Err(Fail::unsupported("Conqueror can't unpack this ZIP archive. Unpack it first."));
        }
        let h = self.vec(place, 30)?;
        let at = place + 30 + u64::from(u16le(&h, 26)) + u64::from(u16le(&h, 28));
        if !h.starts_with(b"PK\x03\x04") || at.checked_add(packed).is_none_or(|e| e > self.file_size) || method == 0 && packed != size {
            return Err(bad());
        }
        self.pack = Pack::Zip { at, packed, crc, deflate: method == 8 };
        self.told = Some(size);
        Ok(())
    }

    /// The image from its start. Each call starts again.
    pub fn reader(&self) -> Result<Box<dyn Read + Send>, Fail> {
        let range = |at: u64, len: u64| BufReader::with_capacity(1 << 20, Range { file: self.file.clone(), at, end: at + len });
        let all = range(0, self.file_size);
        Ok(match self.pack {
            Pack::None => Box::new(all),
            Pack::Xz => Box::new(lzma_rust2::XzReader::new_mem_limit(all, true, MOST_MEMORY)),
            Pack::Gz => Box::new(flate2::bufread::MultiGzDecoder::new(all)),
            Pack::Zst => {
                let mut d = zstd::stream::read::Decoder::with_buffer(all)?;
                d.window_log_max(30)?;
                Box::new(d)
            }
            Pack::Zip { at, packed, crc, deflate } => {
                let from: Box<dyn Read + Send> = if deflate { Box::new(flate2::bufread::DeflateDecoder::new(range(at, packed))) } else { Box::new(range(at, packed)) };
                Box::new(Summed { from, crc: flate2::Crc::new(), want: crc })
            }
        })
    }

    /// The bytes of the file itself, for its hash.
    pub fn file_bytes(&self) -> impl Read + use<> {
        Range { file: self.file.clone(), at: 0, end: self.file_size }
    }

    /// The image as a device. None: it is packed.
    pub fn dev(&self) -> Option<Arc<dyn Dev>> {
        (self.pack == Pack::None).then(|| Arc::new(Raw { file: self.file.clone(), size: self.file_size }) as Arc<dyn Dev>)
    }

    /// The first `len` bytes of the image, or all of a shorter one.
    pub fn head(&self, len: u64) -> Result<Vec<u8>, Fail> {
        let mut buf = vec![0; self.told.unwrap_or(len).min(len) as usize];
        let n = fill(&mut *self.reader()?, &mut buf).map_err(read_fail)?;
        buf.truncate(n);
        Ok(buf)
    }

    /// The size of the image. A `.gz` and some `.zst` files do not tell it: then this unpacks all of the file. `tick` gets the bytes so far.
    pub fn size(&mut self, tick: &mut dyn FnMut(u64) -> Result<(), Fail>) -> Result<u64, Fail> {
        if let Some(n) = self.told {
            return Ok(n);
        }
        let mut from = self.reader()?;
        let mut buf = vec![0; 1 << 20];
        let mut total = 0;
        loop {
            tick(total)?;
            match fill(&mut *from, &mut buf).map_err(read_fail)? {
                0 => break,
                n => total += n as u64,
            }
        }
        self.told = Some(total);
        Ok(total)
    }
    /// The size when it is known without work.
    pub fn told(&self) -> Option<u64> {
        self.told
    }
}
