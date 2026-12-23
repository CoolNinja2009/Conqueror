//! A usual file in the place of a disk. Only a build for tests has this, and only without administrator rights.
use std::any::Any;
use std::fs::{File, OpenOptions};
use std::io;
use std::path::Path;
use std::sync::Arc;

use super::dev::{Facts, Mount, Sys, WriteDev};
use super::session::{Found, Host};
use crate::dev::{read_exact_at, Dev, FileDev};
use crate::job::Fail;

/// The disks of a request are files. The sector size comes from the request.
pub struct Files {
    pub sector: u32,
}

struct Target {
    file: File,
    size: u64,
    sector: u32,
}
impl WriteDev for Target {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        read_exact_at(&self.file, offset, buf)
    }
    #[cfg(windows)]
    fn write_at(&self, mut offset: u64, mut buf: &[u8]) -> io::Result<()> {
        use std::os::windows::fs::FileExt;
        while !buf.is_empty() {
            let n = self.file.seek_write(buf, offset)?;
            if n == 0 {
                return Err(io::ErrorKind::WriteZero.into());
            }
            buf = &buf[n..];
            offset += n as u64;
        }
        Ok(())
    }
    #[cfg(unix)]
    fn write_at(&self, offset: u64, buf: &[u8]) -> io::Result<()> {
        std::os::unix::fs::FileExt::write_all_at(&self.file, buf, offset)
    }
    fn flush(&self) -> io::Result<()> {
        self.file.sync_data()
    }
    fn lock(&self, _: &[(u64, u64)]) -> Result<(), Fail> {
        Ok(())
    }
    fn forget(&self) -> Result<(), Fail> {
        Ok(())
    }
    fn reread(&self) -> Result<(), Fail> {
        Ok(())
    }
}

/// The path of a usual file. A device or a folder is refused.
fn usual(path: &str) -> Result<u64, Fail> {
    let device = path.starts_with("\\\\.\\") || path.starts_with("\\\\?\\") || path.starts_with("/dev/");
    let meta = std::fs::metadata(path)?;
    if device || !meta.is_file() {
        return Err(Fail::protocol("A test disk must be a usual file."));
    }
    Ok(meta.len())
}

impl Sys for Files {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        let size = usual(path)?;
        let name = Path::new(path).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        Ok(Facts { serials: vec![name], model: "file".into(), size, sector: self.sector, ..Default::default() })
    }
    fn open(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        usual(path)?;
        Ok(Arc::new(FileDev::open(path, sector)?))
    }
    fn open_write(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
        let size = usual(path)?;
        let file = OpenOptions::new().read(true).write(true).open(path)?;
        Ok(Box::new(Target { file, size, sector }))
    }
    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        self.open(path, sector)
    }
    fn same(&self, a: &str, b: &str) -> bool {
        same_file(a, b)
    }
    fn lock_source(&self, _: &str, _: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail> {
        Ok(Box::new(()))
    }
    fn random(&self, buf: &mut [u8]) -> Result<(), Fail> {
        super::system_random(buf)
    }
}

/// The session of the tests: a request names each disk as `{"image": <path>, "sector": <n>}`.
pub struct FilesHost;
impl Host for FilesHost {
    fn sys(&self, sector: u32) -> Arc<dyn Sys + Send + Sync> {
        Arc::new(Files { sector })
    }
    fn disks(&self) -> Result<Vec<Found>, Fail> {
        Ok(Vec::new())
    }
    fn images(&self) -> bool {
        true
    }
    fn hold(&self, path: &str) -> Result<Box<dyn Any + Send>, Fail> {
        Ok(Box::new(File::open(path)?))
    }
    fn stuck(&self, _: &str, _: Option<(u64, u64)>) -> Result<Vec<String>, Fail> {
        Ok(Vec::new())
    }
    fn release(&self, _: &str, _: Option<(u64, u64)>) -> Result<(), Fail> {
        Ok(())
    }
    fn lock(&self) -> Result<Box<dyn Any + Send>, Fail> {
        Ok(Box::new(()))
    }
    fn grow(&self, _: &str, _: u64, _: u64) -> Result<(), Fail> {
        Err(Fail::unsupported("A file has no partitions."))
    }
}

#[cfg(unix)]
fn same_file(a: &str, b: &str) -> bool {
    use std::os::unix::fs::MetadataExt;
    match (std::fs::metadata(a), std::fs::metadata(b)) {
        (Ok(x), Ok(y)) => x.dev() == y.dev() && x.ino() == y.ino(),
        _ => a == b,
    }
}
#[cfg(windows)]
fn same_file(a: &str, b: &str) -> bool {
    use std::os::windows::io::AsRawHandle;
    use windows_sys::Win32::Storage::FileSystem::{GetFileInformationByHandle, BY_HANDLE_FILE_INFORMATION};
    let id = |p: &str| {
        let f = File::open(p).ok()?;
        // SAFETY: the handle is open and the call writes one structure.
        let mut i: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
        let ok = unsafe { GetFileInformationByHandle(f.as_raw_handle(), &mut i) };
        (ok != 0).then_some((i.dwVolumeSerialNumber, i.nFileIndexHigh, i.nFileIndexLow))
    };
    match (id(a), id(b)) {
        (Some(x), Some(y)) => x == y,
        _ => a == b,
    }
}
