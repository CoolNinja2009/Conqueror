//! Windows: \\.\PhysicalDriveN, past the cache, with more than one read at the same time.
use std::io;
use std::ptr::{null, null_mut};
use std::sync::Arc;

use windows_sys::Win32::Foundation::{CloseHandle, GetLastError, ERROR_IO_PENDING, GENERIC_READ, GENERIC_WRITE, HANDLE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Security::{GetTokenInformation, TokenElevation, TOKEN_ELEVATION, TOKEN_QUERY};
use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, ReadFile, FILE_FLAG_NO_BUFFERING, FILE_FLAG_OVERLAPPED, FILE_SHARE_DELETE, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING,
};
use windows_sys::Win32::System::Ioctl::{IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, IOCTL_STORAGE_QUERY_PROPERTY, STORAGE_PROPERTY_QUERY};
use windows_sys::Win32::System::Threading::{CreateEventW, GetCurrentProcess, OpenProcessToken};
use windows_sys::Win32::System::IO::{DeviceIoControl, GetOverlappedResult, OVERLAPPED};

use crate::dev::{Aligned, Dev};
use crate::job::{DiskRef, Fail};

/// A handle that closes itself.
pub struct Handle(pub HANDLE);
// SAFETY: a kernel handle can go to another thread.
unsafe impl Send for Handle {}
unsafe impl Sync for Handle {}
impl Drop for Handle {
    fn drop(&mut self) {
        // SAFETY: this value owns the handle.
        unsafe { CloseHandle(self.0) };
    }
}

pub fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain([0]).collect()
}

/// Opens a file or a device. `access` 0 needs no rights.
pub fn open(path: &str, access: u32, flags: u32) -> io::Result<Handle> {
    let w = wide(path);
    // SAFETY: `w` ends with 0.
    let h = unsafe { CreateFileW(w.as_ptr(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, null(), OPEN_EXISTING, flags, null_mut()) };
    if h == INVALID_HANDLE_VALUE { Err(io::Error::last_os_error()) } else { Ok(Handle(h)) }
}

/// A control code for a handle without FILE_FLAG_OVERLAPPED. The number of bytes in `out`.
pub fn ioctl(h: &Handle, code: u32, input: &[u8], out: &mut [u8]) -> io::Result<usize> {
    let mut got = 0u32;
    // SAFETY: both buffers live until the end of the call.
    let ok = unsafe { DeviceIoControl(h.0, code, input.as_ptr().cast(), input.len() as u32, out.as_mut_ptr().cast(), out.len() as u32, &mut got, null_mut()) };
    if ok == 0 { Err(io::Error::last_os_error()) } else { Ok(got as usize) }
}

/// The path of a disk by its number.
pub fn disk_path(number: i64) -> Result<String, Fail> {
    if (0..=1000).contains(&number) { Ok(format!("\\\\.\\PhysicalDrive{number}")) } else { Err(Fail::protocol("The disk number is not valid.")) }
}

struct Raw {
    h: Handle,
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
        if !(buf.as_ptr() as usize).is_multiple_of(512) {
            // memory that the disk does not accept: read through a buffer that it accepts
            let mut a = Aligned::new(buf.len());
            self.read_at(offset, &mut a)?;
            buf.copy_from_slice(&a);
            return Ok(());
        }
        // SAFETY: the event and the OVERLAPPED live until the read ended, because GetOverlappedResult waits for it.
        unsafe {
            let event = Handle(CreateEventW(null(), 1, 0, null()));
            if event.0.is_null() {
                return Err(io::Error::last_os_error());
            }
            let mut at = 0usize;
            while at < buf.len() {
                let take = (buf.len() - at).min(16 << 20);
                let pos = offset + at as u64;
                let mut o: OVERLAPPED = std::mem::zeroed();
                o.Anonymous.Anonymous.Offset = pos as u32;
                o.Anonymous.Anonymous.OffsetHigh = (pos >> 32) as u32;
                o.hEvent = event.0;
                if ReadFile(self.h.0, buf[at..].as_mut_ptr().cast(), take as u32, null_mut(), &mut o) == 0 && GetLastError() != ERROR_IO_PENDING {
                    return Err(io::Error::last_os_error());
                }
                let mut got = 0u32;
                if GetOverlappedResult(self.h.0, &o, &mut got, 1) == 0 {
                    return Err(io::Error::last_os_error());
                }
                if got == 0 {
                    return Err(io::ErrorKind::UnexpectedEof.into());
                }
                at += got as usize;
            }
        }
        Ok(())
    }
}

/// The STORAGE_DEVICE_DESCRIPTOR of an open disk.
pub fn descriptor(h: &Handle) -> io::Result<Vec<u8>> {
    let q = [0u8; std::mem::size_of::<STORAGE_PROPERTY_QUERY>()]; // StorageDeviceProperty, PropertyStandardQuery
    let mut b = vec![0u8; 4096];
    let n = ioctl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, &mut b)?;
    b.truncate(n);
    Ok(b)
}

/// A text of the descriptor, in the same form as descriptor_text in src/plat/win/disks.c.
pub fn descriptor_text(b: &[u8], field: usize) -> String {
    let off = b.get(field..field + 4).map_or(0, |o| u32::from_le_bytes([o[0], o[1], o[2], o[3]]) as usize);
    if off == 0 || off >= b.len() {
        return String::new();
    }
    let end = b[off..].iter().take(256).position(|c| *c == 0).map_or(b.len().min(off + 256), |n| off + n);
    let text: String = String::from_utf8_lossy(&b[off..end]).chars().filter(|c| !c.is_control()).collect();
    text.trim().to_string()
}
pub fn descriptor_model(b: &[u8]) -> String {
    let (vendor, product) = (descriptor_text(b, 12), descriptor_text(b, 16));
    if vendor.is_empty() || product.is_empty() { vendor + &product } else { format!("{vendor} {product}") }
}

/// Opens the disk of a request, past the cache, and proves that it is that disk.
pub fn open_disk(d: &DiskRef) -> Result<Arc<dyn Dev>, Fail> {
    let path = disk_path(d.number)?;
    let plain = open(&path, GENERIC_READ, 0)?;
    let mut g = [0u8; 256];
    let n = ioctl(&plain, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, &[], &mut g)?;
    if n < 32 {
        return Err(Fail::new("io", "The disk does not tell its size."));
    }
    let sector = u32::from_le_bytes([g[20], g[21], g[22], g[23]]);
    let size = u64::from_le_bytes([g[24], g[25], g[26], g[27], g[28], g[29], g[30], g[31]]);
    prove(&plain, d, size)?;
    // the number stays with the disk while `plain` is open
    let h = open(&path, GENERIC_READ, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED)?;
    drop(plain);
    Ok(Arc::new(Raw { h, size, sector }))
}

/// Without a model in the descriptor, the request has the name of the device (as wd_id_diff_ref in src/plat/win/disks_proto.c).
fn same_model(b: &[u8], model: &str) -> bool {
    let own = descriptor_model(b);
    own.is_empty() || own == model
}

/// Only for reads: the disk writer compares the identity of its disks in write/plan.rs.
fn prove(h: &Handle, d: &DiskRef, size: u64) -> Result<(), Fail> {
    let b = descriptor(h)?;
    super::differs((size, d.size), descriptor_text(&b, 24) == d.serial, same_model(&b, &d.model))
}

/// The disk of a request for the commands of the disk itself (SMART and others). It does not go past the cache.
/// Windows wants write access for some of these commands. No caller writes data.
pub fn open_commands(d: &DiskRef) -> Result<Handle, Fail> {
    let h = open(&disk_path(d.number)?, GENERIC_READ | GENERIC_WRITE, 0)?;
    let mut g = [0u8; 256];
    ioctl(&h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, &[], &mut g)?;
    let size = u64::from_le_bytes([g[24], g[25], g[26], g[27], g[28], g[29], g[30], g[31]]);
    prove(&h, d, size)?;
    Ok(h)
}

/// The same with access 0, which needs no rights.
pub fn open_facts(d: &DiskRef) -> Result<Handle, Fail> {
    let h = open(&disk_path(d.number)?, 0, 0)?;
    let mut g = [0u8; 256];
    ioctl(&h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, &[], &mut g)?;
    let size = u64::from_le_bytes([g[24], g[25], g[26], g[27], g[28], g[29], g[30], g[31]]);
    prove(&h, d, size)?;
    Ok(h)
}

/// True with administrator rights.
pub fn elevated() -> bool {
    // SAFETY: the token and the buffer live until the end of the calls. When a call fails, the answer is "yes", because the caller
    // then refuses the test mode.
    unsafe {
        let mut t: HANDLE = null_mut();
        if OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut t) == 0 {
            return true;
        }
        let t = Handle(t);
        let mut e = TOKEN_ELEVATION { TokenIsElevated: 1 };
        let mut n = 0;
        let ok = GetTokenInformation(t.0, TokenElevation, (&raw mut e).cast(), size_of::<TOKEN_ELEVATION>() as u32, &mut n);
        ok == 0 || e.TokenIsElevated != 0
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_disk_without_a_model() {
        let mut b = vec![0u8; 64];
        assert!(super::same_model(&b, "Microsoft Virtual Disk"));
        b[16] = 40;
        b[40..44].copy_from_slice(b"Disk");
        assert!(super::same_model(&b, "Disk") && !super::same_model(&b, "Other") && !super::same_model(&b, ""));
    }
}
