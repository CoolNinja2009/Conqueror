//! Linux: /dev/sdX, past the cache (O_DIRECT).
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::fs::{FileTypeExt, MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use crate::dev::{read_exact_at, Aligned, Dev};
use crate::job::{DiskRef, Fail};

const BLKGETSIZE64: libc::c_ulong = 0x8008_1272;
const BLKSSZGET: libc::c_ulong = 0x1268;

struct Raw {
    file: File,
    size: u64,
    sector: u32,
}
impl Dev for Raw {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if buf.as_ptr() as usize % 4096 != 0 {
            let mut a = Aligned::new(buf.len());
            read_exact_at(&self.file, offset, &mut a)?;
            buf.copy_from_slice(&a);
            return Ok(());
        }
        read_exact_at(&self.file, offset, buf)
    }
}

/// The folder of a disk in /sys, from its device number.
pub fn sys_dir(f: &File) -> io::Result<PathBuf> {
    let m = f.metadata()?;
    if !m.file_type().is_block_device() {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "not a disk"));
    }
    let dev = m.rdev();
    fs::canonicalize(format!("/sys/dev/block/{}:{}", libc::major(dev), libc::minor(dev)))
}

pub fn sys_text(dir: &Path, name: &str) -> Option<String> {
    let s = fs::read_to_string(dir.join(name)).ok()?;
    let s = s.trim().to_string();
    (!s.is_empty()).then_some(s)
}

/// Each serial number that the system knows for this disk (as lx_sys_serial_is in src/plat/linux/disks.c).
pub fn serials(dir: &Path) -> Vec<String> {
    let mut known: Vec<String> = ["serial", "device/serial", "device/wwid"].iter().filter_map(|n| sys_text(dir, n)).collect();
    // USB: the folder of the device is above the one of the disk
    let mut up = dir.to_path_buf();
    for _ in 0..12 {
        if !up.pop() || up.as_os_str() == "/sys" {
            break;
        }
        if let Some(s) = sys_text(&up, "serial") {
            known.push(s);
            break;
        }
    }
    if let Ok(b) = fs::read(dir.join("device/vpd_pg80")) {
        if b.len() > 4 {
            known.push(String::from_utf8_lossy(&b[4..]).trim_matches(|c: char| c.is_whitespace() || c == '\0').to_string());
        }
    }
    if let Some(dev) = sys_text(dir, "dev") {
        if let Ok(t) = fs::read_to_string(format!("/run/udev/data/b{dev}")) {
            for k in ["E:ID_SCSI_SERIAL=", "E:ID_SERIAL_SHORT="] {
                known.extend(t.lines().filter_map(|l| l.strip_prefix(k)).map(|s| s.trim().to_string()));
            }
        }
    }
    known
}

/// The text is one of those serial numbers.
fn serial_is(dir: &Path, want: &str) -> bool {
    let known = serials(dir);
    if known.is_empty() { want.is_empty() || dir.join("loop").exists() } else { known.iter().any(|k| k == want) }
}

/// Opens the disk of a request without the flags for reads. `None` for `flags` means O_RDONLY.
fn open_proved(d: &DiskRef, flags: i32) -> Result<(File, u64), Fail> {
    let name = d.path.strip_prefix("/dev/").filter(|n| !n.is_empty() && !n.contains("..") && !n.contains('\0'));
    if name.is_none() {
        return Err(Fail::protocol("The path of the disk is not valid."));
    }
    let f = OpenOptions::new().read(true).custom_flags(flags | libc::O_CLOEXEC | libc::O_NOFOLLOW).open(&d.path)?;
    let dir = sys_dir(&f)?;
    let mut size = 0u64;
    // SAFETY: the call writes one u64.
    if unsafe { libc::ioctl(f.as_raw_fd(), BLKGETSIZE64 as _, &mut size) } != 0 {
        return Err(io::Error::last_os_error().into());
    }
    super::differs((size, d.size), serial_is(&dir, &d.serial), true)?;
    Ok((f, size))
}

pub fn open_disk(d: &DiskRef) -> Result<Arc<dyn Dev>, Fail> {
    let (file, size) = open_proved(d, libc::O_DIRECT)?;
    let mut sector = 0i32;
    // SAFETY: the call writes one int.
    if unsafe { libc::ioctl(file.as_raw_fd(), BLKSSZGET as _, &mut sector) } != 0 {
        return Err(io::Error::last_os_error().into());
    }
    Ok(Arc::new(Raw { file, size, sector: sector.max(512) as u32 }))
}

/// The disk of a request for the commands of the disk itself (SMART and others).
pub fn open_commands(d: &DiskRef) -> Result<File, Fail> {
    Ok(open_proved(d, libc::O_NONBLOCK)?.0)
}

/// True as root.
pub fn elevated() -> bool {
    // SAFETY: the call has no arguments and cannot fail.
    unsafe { libc::geteuid() == 0 }
}
