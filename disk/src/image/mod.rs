//! Image files and virtual disks (docs/notes/disks-image-protocol.md). Each format reader is a `Dev`, so all readers of
//! disks can also read an image. A later program that writes to disks uses the same readers.
//!
//! All numbers in an image file come from outside. A reader checks each one before it uses it, and a wrong value gives an
//! error of the kind `InvalidData`, which the protocol shows as `damaged`.
use std::fs::{File, OpenOptions};
use std::io;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use serde_json::Value;
use zeroize::Zeroizing;

use crate::dev::{Aligned, Dev};
use crate::job::{Fail, Job};

pub mod browse;
pub mod chain;
pub mod clonezilla;
pub mod cqimg;
pub mod diff;
pub mod ewf;
pub mod iso;
pub mod make;
pub mod ops;
pub mod out;
pub mod packed;
pub mod partclone;
pub mod protect;
pub mod prune;
pub mod qcow2;
pub mod raw;
pub mod source;
pub mod udf;
pub mod vdi;
pub mod vdisk;
pub mod verify;
pub mod vhd;
pub mod vhdx;
pub mod vmdk;

/// The largest virtual disk that a reader accepts.
pub const MOST_SIZE: u64 = 1 << 46;

/// A part of an image that has no data.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Hole {
    /// No file system used it when the image was made. It reads as zeros.
    Unused,
    /// It is zeros.
    Zero,
}

#[derive(Debug, Clone, Default)]
pub struct Info {
    pub format: &'static str,
    pub kind: &'static str,
    /// The bytes of all files of the image.
    pub file_size: u64,
    pub parts: u32,
    pub block: u32,
    pub encrypted: bool,
    /// Unix milliseconds.
    pub time: Option<i64>,
    pub meta: Value,
    pub uuid: Option<String>,
    pub parent: Option<String>,
}

/// An open image: the disk that it contains, as a `Dev`.
pub trait Image: Dev {
    fn info(&self) -> Info;
    /// Some when the whole range has no data in the file.
    fn hole(&self, _offset: u64, _length: u64) -> Option<Hole> {
        None
    }
    /// Some for a Conqueror image: it has the hash of each block, and the images that it needs.
    fn chained(&self) -> Option<&cqimg::CqImage> {
        None
    }
    /// The MD5 of the whole disk that the image tells.
    fn md5(&self) -> Option<[u8; 16]> {
        None
    }
}

/// An image of a request.
pub struct Spec {
    pub path: PathBuf,
    pub format: Option<String>,
    pub password: Option<Zeroizing<String>>,
}

pub(crate) fn bad(what: impl std::fmt::Display) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, format!("The image is damaged: {what}."))
}
pub(crate) fn damaged(what: impl std::fmt::Display) -> Fail {
    Fail::new("damaged", format!("The image is damaged: {what}."))
}
pub(crate) fn unsupported(what: &str) -> Fail {
    Fail::unsupported(format!("Conqueror can't read this image: {what}."))
}

pub(crate) fn be32(b: &[u8], at: usize) -> u32 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u32::from_be_bytes(*c))
}
pub(crate) fn be64(b: &[u8], at: usize) -> u64 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u64::from_be_bytes(*c))
}
/// Writes `v` at `at`. The caller owns a buffer that is large enough.
pub(crate) fn put(b: &mut [u8], at: usize, v: &[u8]) {
    if let Some(s) = b.get_mut(at..at + v.len()) {
        s.copy_from_slice(v);
    }
}

/// CRC-32C (Castagnoli), for VHDX.
pub(crate) fn crc32c(data: &[u8]) -> u32 {
    static TABLE: std::sync::OnceLock<[u32; 256]> = std::sync::OnceLock::new();
    let table = TABLE.get_or_init(|| {
        std::array::from_fn(|i| (0..8).fold(i as u32, |c, _| if c & 1 != 0 { 0x82F6_3B78 ^ (c >> 1) } else { c >> 1 }))
    });
    !data.iter().fold(!0u32, |c, b| table[usize::from((c as u8) ^ b)] ^ (c >> 8))
}

pub(crate) fn is_zero(data: &[u8]) -> bool {
    // SAFETY: each bit pattern is a valid u64.
    let (head, words, tail) = unsafe { data.align_to::<u64>() };
    head.iter().chain(tail).all(|b| *b == 0) && words.iter().all(|w| *w == 0)
}

pub(crate) fn random(buf: &mut [u8]) -> Result<(), Fail> {
    getrandom::fill(buf).map_err(|e| Fail::new("io", format!("The system gave no random numbers: {e}.")))
}

pub fn hex(b: &[u8]) -> String {
    b.iter().map(|c| format!("{c:02x}")).collect()
}

/// Splits a read at the boundaries of `unit`: (number of the unit, offset in the unit, the part of `buf`).
pub(crate) fn pieces(offset: u64, buf: &mut [u8], unit: u64) -> impl Iterator<Item = (u64, u64, &mut [u8])> {
    let mut at = offset;
    let mut rest = buf;
    std::iter::from_fn(move || {
        if rest.is_empty() {
            return None;
        }
        let inside = at % unit;
        let n = (unit - inside).min(rest.len() as u64) as usize;
        let (now, later) = std::mem::take(&mut rest).split_at_mut(n);
        rest = later;
        let out = (at / unit, inside, now);
        at += n as u64;
        Some(out)
    })
}

/// Refuses a read that is not inside the disk.
pub(crate) fn within(offset: u64, len: usize, size: u64) -> io::Result<()> {
    match offset.checked_add(len as u64) {
        Some(end) if end <= size => Ok(()),
        _ => Err(io::ErrorKind::UnexpectedEof.into()),
    }
}

const ALIGN: u64 = 4096;

/// The files of an image as one row of bytes, open for reading only. With `direct`, reads do not come from the cache of
/// the system (for the check after a write).
pub struct Src {
    files: Vec<(File, u64)>,
    size: u64,
    direct: bool,
}

impl Src {
    pub fn open(path: &Path, direct: bool) -> io::Result<Src> {
        Src::open_all(&[path.to_path_buf()], direct)
    }

    pub fn open_all(paths: &[PathBuf], direct: bool) -> io::Result<Src> {
        let mut files = Vec::new();
        let mut size = 0u64;
        for p in paths {
            let f = open_read(p, direct)?;
            let len = f.metadata()?.len();
            size = size.checked_add(len).ok_or_else(|| bad("the files are too large"))?;
            files.push((f, len));
        }
        Ok(Src { files, size, direct })
    }

    /// A file that is open already.
    pub fn from_file(f: File) -> io::Result<Src> {
        let len = f.metadata()?.len();
        Ok(Src { files: vec![(f, len)], size: len, direct: false })
    }

    pub fn size(&self) -> u64 {
        self.size
    }
    pub fn parts(&self) -> u32 {
        self.files.len() as u32
    }

    pub fn read(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size).map_err(|_| bad("the file ends too early"))?;
        let mut start = 0u64;
        let mut done = 0usize;
        for (f, len) in &self.files {
            let at = offset + done as u64;
            if at < start + len && done < buf.len() {
                let n = (start + len - at).min((buf.len() - done) as u64) as usize;
                self.one(f, at - start, &mut buf[done..done + n])?;
                done += n;
            }
            start += len;
        }
        Ok(())
    }

    pub fn vec(&self, offset: u64, len: usize) -> io::Result<Vec<u8>> {
        // the check comes first, so a wrong length does not allocate
        within(offset, len, self.size).map_err(|_| bad("the file ends too early"))?;
        let mut b = vec![0; len];
        self.read(offset, &mut b)?;
        Ok(b)
    }

    fn one(&self, f: &File, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if !self.direct {
            return crate::dev::read_exact_at(f, offset, buf);
        }
        let from = offset / ALIGN * ALIGN;
        let skip = (offset - from) as usize;
        let want = skip + buf.len();
        let mut a = Aligned::new(want.next_multiple_of(ALIGN as usize));
        let mut got = 0;
        while got < want {
            match read_some(f, from + got as u64, &mut a[got..])? {
                0 => return Err(io::ErrorKind::UnexpectedEof.into()),
                n => got += n,
            }
        }
        buf.copy_from_slice(&a[skip..want]);
        Ok(())
    }
}

#[cfg(windows)]
fn read_some(f: &File, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
    std::os::windows::fs::FileExt::seek_read(f, buf, offset)
}
#[cfg(unix)]
fn read_some(f: &File, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
    std::os::unix::fs::FileExt::read_at(f, buf, offset)
}

fn open_read(path: &Path, direct: bool) -> io::Result<File> {
    let mut o = OpenOptions::new();
    o.read(true);
    if direct {
        #[cfg(windows)]
        std::os::windows::fs::OpenOptionsExt::custom_flags(&mut o, windows_sys::Win32::Storage::FileSystem::FILE_FLAG_NO_BUFFERING);
        #[cfg(target_os = "linux")]
        {
            std::os::unix::fs::OpenOptionsExt::custom_flags(&mut o, libc::O_DIRECT);
            // tmpfs and some other file systems have no O_DIRECT
            if let Ok(f) = o.open(path) {
                return Ok(f);
            }
            std::os::unix::fs::OpenOptionsExt::custom_flags(&mut o, 0);
            let f = o.open(path)?;
            // SAFETY: the call takes only numbers.
            unsafe { libc::posix_fadvise(std::os::fd::AsRawFd::as_raw_fd(&f), 0, 0, libc::POSIX_FADV_DONTNEED) };
            return Ok(f);
        }
    }
    o.open(path)
}

/// Writes all of `data` at `offset`.
pub(crate) fn write_at(f: &File, mut offset: u64, mut data: &[u8]) -> io::Result<()> {
    #[cfg(feature = "devtools")]
    fault::take(data.len() as u64)?;
    while !data.is_empty() {
        #[cfg(windows)]
        let n = std::os::windows::fs::FileExt::seek_write(f, data, offset)?;
        #[cfg(unix)]
        let n = std::os::unix::fs::FileExt::write_at(f, data, offset)?;
        if n == 0 {
            return Err(io::ErrorKind::WriteZero.into());
        }
        data = &data[n..];
        offset += n as u64;
    }
    Ok(())
}

/// A full disk for tests: the writes of images fail after this number of bytes.
#[cfg(feature = "devtools")]
pub mod fault {
    use std::sync::atomic::{AtomicU64, Ordering};
    pub static ROOM: AtomicU64 = AtomicU64::new(u64::MAX);
    pub(super) fn take(n: u64) -> std::io::Result<()> {
        let left = ROOM.try_update(Ordering::Relaxed, Ordering::Relaxed, |r| if r == u64::MAX { Some(r) } else { r.checked_sub(n) });
        left.map(drop).map_err(|_| std::io::ErrorKind::StorageFull.into())
    }
}

/// The format of a file, from its content. A raw image has no sign of its own: it needs `format` or a known ending.
pub fn detect(path: &Path) -> Result<&'static str, Fail> {
    if clonezilla::is(path) {
        return Ok("clonezilla");
    }
    let src = Src::open(path, false)?;
    let size = src.size();
    let head = src.vec(0, size.min(512) as usize)?;
    if head.starts_with(cqimg::MAGIC) {
        return Ok("cqimg");
    }
    if head.starts_with(b"vhdxfile") {
        return Ok("vhdx");
    }
    if head.starts_with(b"KDMV") || head.starts_with(b"# Disk DescriptorFile") {
        return Ok("vmdk");
    }
    if head.starts_with(b"QFI\xfb") {
        return Ok("qcow2");
    }
    if head.starts_with(ewf::MAGIC) {
        return Ok("ewf");
    }
    if vdi::is(&head) {
        return Ok("vdi");
    }
    if partclone::is(path) {
        return Ok("partclone");
    }
    if size >= 512 && src.vec(size - 512, 8)? == b"conectix" {
        return Ok("vhd");
    }
    if size >= 34816 && src.vec(32769, 5)? == b"CD001" {
        return Ok("iso");
    }
    let ending = path.extension().and_then(|e| e.to_str()).unwrap_or("").to_ascii_lowercase();
    match ending.as_str() {
        "img" | "dd" | "raw" => Ok("raw"),
        "iso" => Ok("iso"),
        "cqimg" => Err(damaged("the file is not a Conqueror image")),
        "vhd" | "vhdx" | "vmdk" | "qcow2" | "vdi" | "e01" => Err(damaged("the start of the file is wrong")),
        _ => Err(Fail::unsupported("Conqueror can't tell the format of this file.")),
    }
}

pub fn format_name(name: &str) -> Result<&'static str, Fail> {
    ["cqimg", "raw", "vhd", "vhdx", "vmdk", "qcow2", "iso", "vdi", "ewf", "partclone", "clonezilla"].into_iter().find(|f| *f == name).ok_or_else(|| Fail::protocol("Unknown format."))
}

/// Opens an image for reading.
pub fn open(spec: &Spec, direct: bool) -> Result<Box<dyn Image>, Fail> {
    let format = match &spec.format {
        Some(f) => format_name(f)?,
        None => detect(&spec.path)?,
    };
    open_as(&spec.path, format, spec.password.as_ref().map(|p| p.as_str()), direct)
}

pub fn open_as(path: &Path, format: &str, password: Option<&str>, direct: bool) -> Result<Box<dyn Image>, Fail> {
    Ok(match format {
        "cqimg" => Box::new(cqimg::CqImage::open(path, password, direct)?),
        "raw" => Box::new(raw::Raw::open(path, "raw", direct)?),
        "iso" => Box::new(raw::Raw::open(path, "iso", direct)?),
        "vhd" => Box::new(vhd::Vhd::open(Src::open(path, direct)?)?),
        "vhdx" => Box::new(vhdx::Vhdx::open(Src::open(path, direct)?)?),
        "vmdk" => Box::new(vmdk::Vmdk::open(path, direct)?),
        "qcow2" => Box::new(qcow2::Qcow2::open(Src::open(path, direct)?)?),
        "vdi" => Box::new(vdi::Vdi::open(Src::open(path, direct)?)?),
        "ewf" => Box::new(ewf::Ewf::open(path, direct)?),
        "partclone" => Box::new(partclone::Partclone::open(path, direct)?),
        "clonezilla" => Box::new(clonezilla::Clonezilla::open(path, direct)?),
        _ => return Err(Fail::protocol("Unknown format.")),
    })
}

pub type Shared = Arc<dyn Image>;

/// Clears the passwords of a request.
fn wipe<'a>(members: impl Iterator<Item = (&'a String, &'a mut Value)>) {
    for (name, v) in members {
        match v {
            Value::String(s) if name == "password" => zeroize::Zeroize::zeroize(s),
            Value::Object(o) => wipe(o.iter_mut()),
            Value::Array(a) => {
                for x in a {
                    if let Value::Object(o) = x {
                        wipe(o.iter_mut());
                    }
                }
            }
            _ => {}
        }
    }
}

impl Drop for Job {
    fn drop(&mut self) {
        wipe(self.args.iter_mut());
    }
}
