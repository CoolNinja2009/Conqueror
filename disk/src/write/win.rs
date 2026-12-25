//! Windows: \\.\PhysicalDriveN. NOT TESTED AGAINST A DEVICE: only the pure parts have tests.
use std::any::Any;
use std::io;
use std::sync::{Arc, Mutex};

use windows_sys::Win32::Foundation::{GENERIC_READ, GENERIC_WRITE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Storage::FileSystem::{
    FindFirstVolumeW, FindNextVolumeW, FindVolumeClose, FlushFileBuffers, GetFileAttributesW, GetVolumeNameForVolumeMountPointW, GetVolumePathNameW, GetVolumePathNamesForVolumeNameW, ReadFile, WriteFile,
    FILE_FLAG_NO_BUFFERING, FILE_FLAG_WRITE_THROUGH, INVALID_FILE_ATTRIBUTES,
};
use windows_sys::Win32::System::Ioctl::{
    FSCTL_ALLOW_EXTENDED_DASD_IO, FSCTL_DISMOUNT_VOLUME, FSCTL_LOCK_VOLUME, IOCTL_DISK_DELETE_DRIVE_LAYOUT, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
    IOCTL_DISK_GET_LENGTH_INFO, IOCTL_DISK_IS_WRITABLE, IOCTL_DISK_UPDATE_PROPERTIES,
};
use windows_sys::Win32::System::IO::OVERLAPPED;

use super::dev::{Facts, Mount, Sys, WriteDev};
use crate::dev::{Aligned, Dev};
use crate::fs::{u32le, u64le};
use crate::job::{DiskRef, Fail};
use crate::sys::{descriptor, descriptor_model, descriptor_text, ioctl, open, wide, Handle};

const MOST_DISKS: u32 = 64;
const IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: u32 = 0x0056_0000;

pub struct Windows;

#[path = "win_pc_start.rs"]
mod win_pc_start;
#[path = "win_usb_sys.rs"]
mod win_usb_sys;

/// The number in "\\.\PhysicalDriveN". No other path is a disk.
fn disk_number(path: &str) -> Result<u32, Fail> {
    let n = path.strip_prefix("\\\\.\\PhysicalDrive").filter(|n| !n.is_empty() && n.len() <= 4 && n.bytes().all(|c| c.is_ascii_digit()));
    n.and_then(|n| n.parse().ok()).ok_or_else(|| Fail::protocol("The path of the disk is not valid."))
}

/// VOLUME_DISK_EXTENTS: (disk, start, length) of each extent.
fn extents(b: &[u8]) -> Vec<(u32, u64, u64)> {
    let count = (u32le(b, 0) as usize).min(b.len().saturating_sub(8) / 24);
    (0..count).map(|i| 8 + i * 24).map(|at| (u32le(b, at), u64le(b, at + 8), u64le(b, at + 16))).collect()
}

/// (size, sector size) of an open disk.
fn geometry(h: &Handle) -> Result<(u64, u32), Fail> {
    let mut g = [0u8; 256];
    if ioctl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, &[], &mut g)? < 32 {
        return Err(Fail::new("io", "The disk does not tell its size."));
    }
    Ok((u64le(&g, 24), u32le(&g, 20)))
}

struct Identity {
    serial: String,
    model: String,
    size: u64,
    sector: u32,
}
fn identity(n: u32) -> Result<(Handle, Identity), Fail> {
    let h = open(&format!("\\\\.\\PhysicalDrive{n}"), 0, 0)?;
    let (size, sector) = geometry(&h)?;
    let d = descriptor(&h)?;
    let i = Identity { serial: descriptor_text(&d, 24), model: descriptor_model(&d), size, sector };
    Ok((h, i))
}

struct Volume {
    /// "\\?\Volume{...}" without the last backslash.
    path: String,
    /// The first folder or drive letter where it is, or the path.
    name: String,
    mounts: Vec<String>,
    extents: Vec<(u32, u64, u64)>,
}

fn text(b: &[u16]) -> String {
    String::from_utf16_lossy(&b[..b.iter().position(|c| *c == 0).unwrap_or(b.len())])
}

fn volumes() -> Result<Vec<Volume>, Fail> {
    let mut list = Vec::new();
    let mut name = [0u16; 512];
    // SAFETY: the buffer has the length that the call gets.
    let find = unsafe { FindFirstVolumeW(name.as_mut_ptr(), name.len() as u32) };
    if find == INVALID_HANDLE_VALUE {
        return Err(io::Error::last_os_error().into());
    }
    loop {
        let full = text(&name);
        let path = full.trim_end_matches('\\').to_string();
        let mut paths = [0u16; 2048];
        let mut got = 0;
        // SAFETY: as above, and `name` ends with 0.
        let ok = unsafe { GetVolumePathNamesForVolumeNameW(name.as_ptr(), paths.as_mut_ptr(), paths.len() as u32, &mut got) };
        let mounts: Vec<String> = if ok != 0 { paths.split(|c| *c == 0).take_while(|p| !p.is_empty()).map(String::from_utf16_lossy).collect() } else { Vec::new() };
        let mut b = [0u8; 8 + 24 * 64];
        // a volume without extents (a CD drive with no disc) is not on a disk that the writer knows
        let ext = open(&path, 0, 0).and_then(|h| ioctl(&h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, &[], &mut b)).map(|n| extents(&b[..n])).unwrap_or_default();
        list.push(Volume { name: mounts.first().cloned().unwrap_or_else(|| path.clone()), path, mounts, extents: ext });
        // SAFETY: as above.
        if unsafe { FindNextVolumeW(find, name.as_mut_ptr(), name.len() as u32) } == 0 {
            break;
        }
    }
    // SAFETY: the handle is from FindFirstVolumeW.
    unsafe { FindVolumeClose(find) };
    Ok(list)
}

/// The name "\\\\?\\Volume{...}" of the volume with this file, without the last backslash.
fn volume_of_file(file: &str) -> Option<String> {
    let w = wide(file);
    let (mut root, mut name) = ([0u16; 1024], [0u16; 64]);
    // SAFETY: `w` ends with 0, and each buffer has the length that the call gets.
    let ok = unsafe { GetVolumePathNameW(w.as_ptr(), root.as_mut_ptr(), root.len() as u32) != 0 && GetVolumeNameForVolumeMountPointW(root.as_ptr(), name.as_mut_ptr(), name.len() as u32) != 0 };
    ok.then(|| text(&name).trim_end_matches('\\').to_string())
}

/// The running system has this file open. Its page file gives ERROR_SHARING_VIOLATION (32) here. The page file of a Windows that doesn't run
/// opens as each other file: a restored Windows has one too, and its disk is not the disk of the running system.
fn in_use(path: &str) -> bool {
    let w = wide(path);
    // SAFETY: `w` ends with 0.
    let found = unsafe { GetFileAttributesW(w.as_ptr()) } != INVALID_FILE_ATTRIBUTES;
    if found { std::fs::File::open(path).is_err() } else { io::Error::last_os_error().raw_os_error() == Some(32) }
}

/// Windows, its page file or its hibernation file is on this volume.
fn of_the_system(v: &Volume, drive: &str) -> bool {
    v.mounts.iter().any(|m| {
        m.trim_end_matches('\\').eq_ignore_ascii_case(drive) || ["pagefile.sys", "swapfile.sys", "hiberfil.sys"].iter().any(|f| in_use(&format!("{m}{f}")))
    })
}

/// One transfer at an offset on a handle without FILE_FLAG_OVERLAPPED.
fn transfer(h: &Handle, offset: u64, buf: *mut u8, len: usize, write: bool) -> io::Result<()> {
    let mut at = 0;
    while at < len {
        let take = (len - at).min(8 << 20) as u32;
        let pos = offset + at as u64;
        let mut got = 0;
        // SAFETY: `buf` has `len` bytes and lives until the call ends; the handle is synchronous.
        let ok = unsafe {
            let mut o: OVERLAPPED = std::mem::zeroed();
            o.Anonymous.Anonymous.Offset = pos as u32;
            o.Anonymous.Anonymous.OffsetHigh = (pos >> 32) as u32;
            if write { WriteFile(h.0, buf.add(at), take, &mut got, &mut o) } else { ReadFile(h.0, buf.add(at), take, &mut got, &mut o) }
        };
        if ok == 0 {
            return Err(io::Error::last_os_error());
        }
        if got == 0 {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        at += got as usize;
    }
    Ok(())
}

fn read_handle(h: &Handle, offset: u64, buf: &mut [u8]) -> io::Result<()> {
    if (buf.as_ptr() as usize).is_multiple_of(4096) {
        return transfer(h, offset, buf.as_mut_ptr(), buf.len(), false);
    }
    let mut a = Aligned::new(buf.len());
    transfer(h, offset, a.as_mut_ptr(), a.len(), false)?;
    buf.copy_from_slice(&a);
    Ok(())
}

struct Disk {
    h: Handle,
    number: u32,
    size: u64,
    sector: u32,
    locks: Mutex<Vec<Handle>>,
}
impl Disk {
    fn control(&self, code: u32) -> io::Result<()> {
        ioctl(&self.h, code, &[], &mut []).map(|_| ())
    }
}
impl WriteDev for Disk {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        read_handle(&self.h, offset, buf)
    }
    fn write_at(&self, offset: u64, buf: &[u8]) -> io::Result<()> {
        if (buf.as_ptr() as usize).is_multiple_of(4096) {
            // the call only reads the buffer
            return transfer(&self.h, offset, buf.as_ptr().cast_mut(), buf.len(), true);
        }
        let mut a = Aligned::new(buf.len());
        a.copy_from_slice(buf);
        transfer(&self.h, offset, a.as_mut_ptr(), a.len(), true)
    }
    fn flush(&self) -> io::Result<()> {
        // SAFETY: the handle is open.
        if unsafe { FlushFileBuffers(self.h.0) } == 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
    }
    fn lock(&self, ranges: &[(u64, u64)]) -> Result<(), Fail> {
        for v in volumes()? {
            let hit = v.extents.iter().any(|e| e.0 == self.number && ranges.iter().any(|r| r.0 < e.1.saturating_add(e.2) && e.1 < r.0.saturating_add(r.1)));
            if !hit {
                continue;
            }
            if v.extents.iter().any(|e| e.0 != self.number) {
                return Err(Fail::new("locked", format!("{} is on more than one disk. Conqueror doesn't write to it.", v.name)));
            }
            let h = lock_volume(&v, GENERIC_READ | GENERIC_WRITE)?;
            ioctl(&h, FSCTL_DISMOUNT_VOLUME, &[], &mut []).map_err(|e| Fail::new("locked", format!("{} can't be dismounted: {e}", v.name)))?;
            self.locks.lock().unwrap().push(h);
        }
        Ok(())
    }
    fn forget(&self) -> Result<(), Fail> {
        // a disk without a table refuses this
        let _ = self.control(IOCTL_DISK_DELETE_DRIVE_LAYOUT);
        self.reread()
    }
    fn reread(&self) -> Result<(), Fail> {
        self.control(IOCTL_DISK_UPDATE_PROPERTIES).map_err(|e| Fail::new("io", format!("Windows didn't read the disk again: {e}")))
    }
}

fn lock_volume(v: &Volume, access: u32) -> Result<Handle, Fail> {
    let fail = |e: io::Error| Fail::new("locked", format!("{} is in use and can't be locked: {e}", v.name));
    let h = open(&v.path, access, 0).map_err(fail)?;
    let mut tries = 0;
    loop {
        match ioctl(&h, FSCTL_LOCK_VOLUME, &[], &mut []) {
            Ok(_) => return Ok(h),
            Err(e) if tries == 10 => return Err(fail(e)),
            Err(_) => std::thread::sleep(std::time::Duration::from_millis(200)),
        }
        tries += 1;
    }
}

/// A shadow copy or a locked volume.
struct Source {
    h: Handle,
    size: u64,
    sector: u32,
}
impl Dev for Source {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        read_handle(&self.h, offset, buf)
    }
}

impl Sys for Windows {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        let n = disk_number(path)?;
        let (h, i) = identity(n)?;
        let drive = std::env::var("SystemDrive").unwrap_or_else(|_| "C:".into());
        let all = volumes()?;
        // without the volume of Windows nobody knows which disk must not be written
        if !all.iter().any(|v| !v.extents.is_empty() && v.mounts.iter().any(|m| m.trim_end_matches('\\').eq_ignore_ascii_case(&drive))) {
            return Err(Fail::new("engine", "Windows doesn't tell where the running system is."));
        }
        let mut facts = Facts { model: i.model.clone(), size: i.size, sector: i.sector, ..Default::default() };
        if !i.serial.is_empty() {
            facts.serials.push(i.serial.clone());
        }
        let mut used = Vec::new();
        for v in &all {
            for e in v.extents.iter().filter(|e| e.0 == n) {
                facts.mounted.push(Mount { start: e.1, length: e.2, name: v.name.clone() });
                if of_the_system(v, &drive) {
                    used.push((e.1, e.2));
                }
            }
        }
        facts.system = !used.is_empty();
        facts.system_parts = Some(used);
        facts.read_only = ioctl(&h, IOCTL_DISK_IS_WRITABLE, &[], &mut []).is_err_and(|e| e.raw_os_error() == Some(19));
        // a USB case can say "moving parts" for flash memory
        facts.solid = match crate::facts::seek_penalty(&h) {
            Some(true) if crate::facts::usb_vendor(i64::from(n)) != 0 => None,
            penalty => penalty.map(|p| !p),
        };
        facts.twin = (0..MOST_DISKS)
            .filter(|other| *other != n)
            .filter_map(|other| identity(other).ok())
            .any(|(_, o)| o.serial == i.serial && o.model == i.model && o.size == i.size);
        Ok(facts)
    }

    fn commands(&self, _: &str) -> Result<super::purge::Wire, Fail> {
        // Windows refuses Format, Sanitize and the security commands of ATA outside of Windows PE
        Err(Fail::unsupported("Windows doesn't let programs send the erase command to a disk."))
    }

    fn open(&self, path: &str, _: u32) -> Result<Arc<dyn Dev>, Fail> {
        let n = disk_number(path)?;
        let (_, i) = identity(n)?;
        crate::sys::open_disk(&DiskRef { number: i64::from(n), serial: i.serial, model: i.model, size: i.size, ..Default::default() })
    }

    fn open_write(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
        let number = disk_number(path)?;
        let h = open(path, GENERIC_READ | GENERIC_WRITE, FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH)?;
        let (size, real) = geometry(&h)?;
        if real != sector {
            return Err(Fail::new("identity", "The sector size of the target changed."));
        }
        Ok(Box::new(Disk { h, number, size, sector, locks: Mutex::new(Vec::new()) }))
    }

    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        if !(path.starts_with("\\\\?\\") || path.starts_with("\\\\.\\")) || path.contains("PhysicalDrive") {
            return Err(Fail::protocol("The path of a volume is not valid."));
        }
        let h = open(path.trim_end_matches('\\'), GENERIC_READ, FILE_FLAG_NO_BUFFERING)?;
        // the last sectors of a volume are behind the end of its file system
        let _ = ioctl(&h, FSCTL_ALLOW_EXTENDED_DASD_IO, &[], &mut []);
        let mut b = [0u8; 8];
        ioctl(&h, IOCTL_DISK_GET_LENGTH_INFO, &[], &mut b)?;
        Ok(Arc::new(Source { h, size: u64::from_le_bytes(b), sector }))
    }

    fn same(&self, a: &str, b: &str) -> bool {
        a.eq_ignore_ascii_case(b)
    }

    fn holds(&self, file: &str, disk: &str) -> Vec<(u64, u64)> {
        let (Ok(n), Some(path)) = (disk_number(disk), volume_of_file(file)) else { return Vec::new() };
        let all = volumes().unwrap_or_default();
        let on = all.iter().filter(|v| v.path.eq_ignore_ascii_case(&path)).flat_map(|v| &v.extents);
        on.filter(|e| e.0 == n).map(|e| (e.1, e.2)).collect()
    }

    fn lock_source(&self, path: &str, mount: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail> {
        let n = disk_number(path)?;
        let v = volumes()?.into_iter().find(|v| v.extents.iter().any(|e| e.0 == n && e.1 == mount.start));
        let v = v.ok_or_else(|| Fail::new("locked", "The volume is gone."))?;
        Ok(Box::new(lock_volume(&v, GENERIC_READ)?))
    }

    fn random(&self, buf: &mut [u8]) -> Result<(), Fail> {
        super::system_random(buf)
    }

    fn pc_start(&self) -> Option<&dyn super::pc_start::Host> {
        Some(self)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_physical_drives_are_disks() {
        assert_eq!(disk_number("\\\\.\\PhysicalDrive12").unwrap(), 12);
        for bad in ["\\\\.\\PhysicalDrive", "\\\\.\\PhysicalDrive-1", "\\\\.\\C:", "C:\\a.img", "\\\\.\\PhysicalDrive1\\x", "\\\\.\\PhysicalDrive99999"] {
            assert!(disk_number(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn the_page_file_of_a_windows_that_does_not_run_is_not_the_running_system() {
        use std::os::windows::fs::OpenOptionsExt;
        let dir = std::env::temp_dir().join(format!("cq-review-page-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let v = Volume { path: String::new(), name: String::new(), mounts: vec![format!("{}\\", dir.display())], extents: Vec::new() };
        let of = |v: &Volume| of_the_system(v, "C:");
        assert!(!of(&v));
        for f in ["pagefile.sys", "swapfile.sys", "hiberfil.sys"] {
            let file = dir.join(f);
            std::fs::write(&file, "old").unwrap();
            assert!(!of(&v), "{f}");
            // the kernel gives nobody else a page file that it uses
            let held = std::fs::OpenOptions::new().read(true).share_mode(0).open(&file).unwrap();
            assert!(of(&v), "{f}");
            drop(held);
            std::fs::remove_file(&file).unwrap();
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_volume_of_a_file() {
        let me = std::env::current_exe().unwrap();
        let name = volume_of_file(me.to_str().unwrap()).unwrap();
        assert!(name.starts_with("\\\\?\\Volume{") && name.ends_with('}'), "{name}");
        assert!(volumes().unwrap().iter().any(|v| v.path.eq_ignore_ascii_case(&name)));
    }

    #[test]
    fn extents_of_a_short_answer() {
        let mut b = vec![0; 8 + 48];
        b[0] = 9;
        b[8] = 3;
        b[16] = 1;
        b[24] = 2;
        assert_eq!(extents(&b), vec![(3, 1, 2), (0, 0, 0)]);
        assert!(extents(&[]).is_empty());
    }
}
