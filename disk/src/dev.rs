//! A disk, a partition or an image as a row of bytes that can only be read.
use std::alloc::{alloc_zeroed, dealloc, handle_alloc_error, Layout};
use std::fs::File;
use std::io;
use std::ops::{Deref, DerefMut};
use std::sync::Arc;

/// Reads at an offset, from more than one thread at the same time.
///
/// A disk takes only whole sectors and memory of an `Aligned`. Use `read_bytes` for all other reads.
pub trait Dev: Send + Sync {
    fn size(&self) -> u64;
    /// The logical sector size: 512 or 4096 in most cases.
    fn sector(&self) -> u32;
    /// Fills all of `buf`, or gives an error.
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()>;
}

/// Memory that a read past the cache accepts: it starts at a whole 4096 bytes.
pub struct Aligned {
    at: *mut u8,
    len: usize,
}
const ALIGN: usize = 4096;
// SAFETY: the memory belongs to this value alone.
unsafe impl Send for Aligned {}
unsafe impl Sync for Aligned {}
impl Aligned {
    pub fn new(len: usize) -> Aligned {
        let layout = Layout::from_size_align(len.max(1), ALIGN).expect("the size of a buffer");
        // SAFETY: the size is not 0.
        let at = unsafe { alloc_zeroed(layout) };
        if at.is_null() {
            handle_alloc_error(layout);
        }
        Aligned { at, len }
    }
}
impl Drop for Aligned {
    fn drop(&mut self) {
        // SAFETY: the same layout as in `new`.
        unsafe { dealloc(self.at, Layout::from_size_align_unchecked(self.len.max(1), ALIGN)) }
    }
}
impl Deref for Aligned {
    type Target = [u8];
    fn deref(&self) -> &[u8] {
        // SAFETY: `at` has `len` bytes, all of them set.
        unsafe { std::slice::from_raw_parts(self.at, self.len) }
    }
}
impl DerefMut for Aligned {
    fn deref_mut(&mut self) -> &mut [u8] {
        // SAFETY: as above, and `self` is the only owner.
        unsafe { std::slice::from_raw_parts_mut(self.at, self.len) }
    }
}

/// Any range of bytes: it reads the whole sectors around it.
pub fn read_bytes(dev: &dyn Dev, offset: u64, len: usize) -> io::Result<Vec<u8>> {
    let sector = u64::from(dev.sector().max(1));
    let end = offset.checked_add(len as u64).filter(|e| *e <= dev.size()).ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "a read past the end of the disk"))?;
    if len == 0 {
        return Ok(Vec::new());
    }
    let from = offset / sector * sector;
    let to = end.div_ceil(sector) * sector;
    let mut buf = Aligned::new(usize::try_from(to - from).map_err(|_| io::Error::from(io::ErrorKind::OutOfMemory))?);
    if to <= dev.size() {
        dev.read_at(from, &mut buf)?;
    } else {
        // an image whose length is not a whole number of sectors
        let have = (dev.size() - from) as usize;
        dev.read_at(from, &mut buf[..have])?;
    }
    let skip = (offset - from) as usize;
    Ok(buf[skip..skip + len].to_vec())
}

/// A file in the place of a disk.
pub struct FileDev {
    file: File,
    size: u64,
    sector: u32,
}
impl FileDev {
    pub fn open(path: &str, sector: u32) -> io::Result<FileDev> {
        let file = File::open(path)?;
        let size = file.metadata()?.len();
        Ok(FileDev { file, size, sector })
    }
}
impl Dev for FileDev {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        read_exact_at(&self.file, offset, buf)
    }
}

#[cfg(windows)]
pub fn read_exact_at(f: &File, mut offset: u64, mut buf: &mut [u8]) -> io::Result<()> {
    use std::os::windows::fs::FileExt;
    while !buf.is_empty() {
        match f.seek_read(buf, offset)? {
            0 => return Err(io::ErrorKind::UnexpectedEof.into()),
            n => {
                buf = &mut buf[n..];
                offset += n as u64;
            }
        }
    }
    Ok(())
}
#[cfg(unix)]
pub fn read_exact_at(f: &File, offset: u64, buf: &mut [u8]) -> io::Result<()> {
    std::os::unix::fs::FileExt::read_exact_at(f, buf, offset)
}

/// Bytes in memory, for tests.
pub struct MemDev(pub Vec<u8>, pub u32);
impl Dev for MemDev {
    fn size(&self) -> u64 {
        self.0.len() as u64
    }
    fn sector(&self) -> u32 {
        self.1
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let from = usize::try_from(offset).ok().filter(|o| o.checked_add(buf.len()).is_some_and(|e| e <= self.0.len()));
        let from = from.ok_or(io::ErrorKind::UnexpectedEof)?;
        buf.copy_from_slice(&self.0[from..from + buf.len()]);
        Ok(())
    }
}

/// A part of another device.
pub struct Window {
    dev: Arc<dyn Dev>,
    start: u64,
    length: u64,
}
impl Window {
    /// The caller proved that the range is on the device.
    pub fn new(dev: Arc<dyn Dev>, start: u64, length: u64) -> Window {
        Window { dev, start, length }
    }
}
impl Dev for Window {
    fn size(&self) -> u64 {
        self.length
    }
    fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if offset.checked_add(buf.len() as u64).is_none_or(|e| e > self.length) {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        self.dev.read_at(self.start + offset, buf)
    }
}

/// A device with bad and slow sectors, for tests (section 5 of the plan).
pub struct Faulty {
    pub dev: Arc<dyn Dev>,
    /// Ranges (offset, length) that give a read error.
    pub bad: Vec<(u64, u64)>,
    /// Ranges (offset, length) that answer after this many milliseconds.
    pub slow: Vec<(u64, u64, u64)>,
}
impl Dev for Faulty {
    fn size(&self) -> u64 {
        self.dev.size()
    }
    fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = offset + buf.len() as u64;
        for (o, l, ms) in &self.slow {
            if *o < end && offset < o + l {
                std::thread::sleep(std::time::Duration::from_millis(*ms));
            }
        }
        if self.bad.iter().any(|(o, l)| *o < end && offset < o + l) {
            return Err(io::Error::other("a bad sector"));
        }
        self.dev.read_at(offset, buf)
    }
}
