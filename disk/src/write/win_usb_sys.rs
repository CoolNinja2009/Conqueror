//! `win_usb::Installer` on Windows. NOT TESTED AGAINST A DEVICE: a test never formats a volume, opens an ISO file as a drive or starts dism.
//!
//! The two DLLs load from System32 at run time, so a file next to the program can't take their place.
use std::ffi::c_void;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};

use windows_sys::core::GUID;
use windows_sys::Win32::Foundation::{FreeLibrary, GENERIC_READ, GENERIC_WRITE, HANDLE, HMODULE};
use windows_sys::Win32::Storage::FileSystem::{FlushFileBuffers, GetLogicalDrives, GetVolumeNameForVolumeMountPointW};
use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32};

use super::win_pc_start::system32;
use super::{disk_number, identity, ioctl, open, text, volumes, Windows};
use crate::fs::u32le;
use crate::job::Fail;
use crate::sys::{descriptor, wide, Handle};
use crate::write::pc_start::Volume;
use crate::write::win_usb::{Attached, Installer};

const IOCTL_STORAGE_GET_DEVICE_NUMBER: u32 = 0x002D_1080;
const FILE_DEVICE_CD_ROM: u32 = 2;

/// True when the descriptor of a disk says that the user can take it out. The bus: 4 FireWire, 7 USB, 12 SD, 13 MMC.
pub(super) fn external(descriptor: &[u8]) -> Option<bool> {
    let bus = descriptor.get(28..32).map(|b| u32le(b, 0))?;
    // storage that is soldered to the board is MMC too, and it isn't removable media
    Some(matches!(bus, 4 | 7 | 12) || descriptor.get(10) == Some(&1))
}

struct Library(HMODULE);
impl Library {
    fn open(name: &str) -> Result<Library, Fail> {
        // SAFETY: the text ends with 0.
        let m = unsafe { LoadLibraryExW(wide(name).as_ptr(), std::ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32) };
        if m.is_null() { Err(Fail::new("engine", format!("Windows has no {name}."))) } else { Ok(Library(m)) }
    }
    /// The address of a function. `name` ends with 0.
    fn get(&self, name: &[u8]) -> Result<unsafe extern "system" fn() -> isize, Fail> {
        debug_assert!(name.ends_with(b"\0"));
        // SAFETY: the module is open, and the name ends with 0.
        unsafe { GetProcAddress(self.0, name.as_ptr()) }.ok_or_else(|| Fail::new("engine", "Windows doesn't have a function that Conqueror needs."))
    }
}
impl Drop for Library {
    fn drop(&mut self) {
        // SAFETY: the module is open, and nothing of it is in use.
        unsafe { FreeLibrary(self.0) };
    }
}

type FormatEx = unsafe extern "system" fn(*const u16, u32, *const u16, *const u16, u8, u32, unsafe extern "system" fn(u32, u32, *mut c_void) -> u8);

/// 0: no end yet, 1: good, 2: failed. One format runs at a time: the program has one job.
static ENDED: AtomicU32 = AtomicU32::new(0);
unsafe extern "system" fn on_format(command: u32, _: u32, info: *mut c_void) -> u8 {
    // DONE has a BOOLEAN
    if command == 11 {
        // SAFETY: Windows gives a pointer to a BOOLEAN, or none.
        let good = !info.is_null() && unsafe { *info.cast::<u8>() } != 0;
        ENDED.store(if good { 1 } else { 2 }, Ordering::SeqCst);
    }
    1
}

#[repr(C)]
struct StorageType {
    device: u32,
    vendor: GUID,
}
type OpenVirtualDisk = unsafe extern "system" fn(*const StorageType, *const u16, i32, i32, *const c_void, *mut HANDLE) -> u32;
type AttachVirtualDisk = unsafe extern "system" fn(HANDLE, *const c_void, i32, u32, *const c_void, *const c_void) -> u32;
type PhysicalPath = unsafe extern "system" fn(HANDLE, *mut u32, *mut u16) -> u32;

/// The ISO file is a drive until the handle closes.
struct Iso {
    letter: String,
    _handle: Handle,
    _library: Library,
}
impl Attached for Iso {
    fn root(&self) -> PathBuf {
        PathBuf::from(format!("{}\\", self.letter))
    }
}

/// The letter of a CD drive with this number.
fn letter_of_cd(number: u32) -> Option<String> {
    // SAFETY: the call has no arguments.
    let used = unsafe { GetLogicalDrives() };
    (b'A'..=b'Z').filter(|c| used & (1 << (c - b'A')) != 0).map(|c| format!("{}:", c as char)).find(|l| {
        let mut b = [0u8; 12];
        let got = open(&format!("\\\\.\\{l}"), 0, 0).and_then(|h| ioctl(&h, IOCTL_STORAGE_GET_DEVICE_NUMBER, &[], &mut b));
        got.is_ok_and(|n| n == 12) && u32le(&b, 0) == FILE_DEVICE_CD_ROM && u32le(&b, 4) == number
    })
}

impl Installer for Windows {
    fn external(&self, disk: &str) -> Option<bool> {
        let (h, _) = disk_number(disk).and_then(identity).ok()?;
        external(&descriptor(&h).ok()?)
    }

    fn dism(&self) -> PathBuf {
        system32("Dism.exe")
    }

    fn format(&self, disk: &str, start: u64, label: &str) -> Result<(), Fail> {
        let n = disk_number(disk)?;
        let library = Library::open("fmifs.dll")?;
        // SAFETY: FormatEx of fmifs.dll has this form (as in src/plat/win/disks_native.c).
        let format: FormatEx = unsafe { std::mem::transmute(library.get(b"FormatEx\0")?) };
        let (fs, name) = (wide("NTFS"), wide(label));
        // 11: removable media, 12: a hard disk
        let (h, _) = identity(n)?;
        let media = if descriptor(&h)?.get(10) == Some(&1) { 11 } else { 12 };
        drop(h);
        // a format fails for a moment while another program looks at the new volume
        for i in 0..6 {
            if i > 0 {
                std::thread::sleep(std::time::Duration::from_secs(1));
            }
            // the volume again by its place, on this disk only
            let v = volumes()?.into_iter().find(|v| v.extents.len() == 1 && v.extents[0].0 == n && v.extents[0].1 == start);
            let v = v.ok_or_else(|| Fail::new("identity", "The new partition is gone."))?;
            let root = wide(&v.path);
            ENDED.store(0, Ordering::SeqCst);
            // SAFETY: each text ends with 0 and lives until the call ends. The callback has the form that Windows calls.
            unsafe { format(root.as_ptr(), media, fs.as_ptr(), name.as_ptr(), 1, 0, on_format) };
            if ENDED.load(Ordering::SeqCst) == 1 {
                return Ok(());
            }
        }
        Err(Fail::new("engine", "Windows didn't format the new partition."))
    }

    fn attach(&self, iso: &Path) -> Result<Box<dyn Attached>, Fail> {
        let fail = |e: u32| Fail::new("io", format!("Windows can't open the ISO file as a drive: {}", std::io::Error::from_raw_os_error(e as i32)));
        let library = Library::open("virtdisk.dll")?;
        // SAFETY: the three functions have these forms (virtdisk.h).
        let (open_disk, attach, physical): (OpenVirtualDisk, AttachVirtualDisk, PhysicalPath) =
            unsafe { (std::mem::transmute(library.get(b"OpenVirtualDisk\0")?), std::mem::transmute(library.get(b"AttachVirtualDisk\0")?), std::mem::transmute(library.get(b"GetVirtualDiskPhysicalPath\0")?)) };
        let kind = StorageType { device: 1, vendor: GUID::from_u128(0xec984aec_a0f9_47e9_901f_71415a66345b) };
        let path = wide(&iso.to_string_lossy());
        let mut h: HANDLE = std::ptr::null_mut();
        // SAFETY: the text ends with 0, and `h` gets the handle. VIRTUAL_DISK_ACCESS_READ: to open and to read only.
        let e = unsafe { open_disk(&kind, path.as_ptr(), 0x000D_0000, 0, std::ptr::null(), &mut h) };
        if e != 0 {
            return Err(fail(e));
        }
        let handle = Handle(h);
        // SAFETY: the handle is open. Read-only, and without a permanent life: the drive goes when the handle closes.
        let e = unsafe { attach(handle.0, std::ptr::null(), 1, 0, std::ptr::null(), std::ptr::null()) };
        if e != 0 {
            return Err(fail(e));
        }
        let mut b = [0u16; 260];
        let mut size = std::mem::size_of_val(&b) as u32;
        // SAFETY: the buffer has the size that the call gets.
        let e = unsafe { physical(handle.0, &mut size, b.as_mut_ptr()) };
        if e != 0 {
            return Err(fail(e));
        }
        let name = text(&b);
        let number = name.to_ascii_uppercase().strip_prefix("\\\\.\\CDROM").and_then(|n| n.parse().ok()).ok_or_else(|| Fail::new("io", "Windows opened the ISO file in another form."))?;
        for _ in 0..40 {
            if let Some(letter) = letter_of_cd(number) {
                return Ok(Box::new(Iso { letter, _handle: handle, _library: library }));
            }
            std::thread::sleep(std::time::Duration::from_millis(250));
        }
        Err(Fail::new("io", "Windows gave the ISO file no drive letter."))
    }

    fn root_of(&self, letter: &str) -> Option<String> {
        let path = wide(&format!("{letter}\\"));
        let mut name = [0u16; 64];
        // SAFETY: `path` ends with 0, and the buffer has the length that the call gets.
        let ok = unsafe { GetVolumeNameForVolumeMountPointW(path.as_ptr(), name.as_mut_ptr(), name.len() as u32) };
        (ok != 0).then(|| text(&name))
    }

    fn flush(&self, volume: &Volume) -> Result<(), Fail> {
        let fail = |e: std::io::Error| Fail::new("io", format!("Windows can't write the last files to the disk: {e}"));
        let h = open(volume.root.trim_end_matches('\\'), GENERIC_READ | GENERIC_WRITE, 0).map_err(fail)?;
        // SAFETY: the handle is open.
        if unsafe { FlushFileBuffers(h.0) } == 0 { Err(fail(std::io::Error::last_os_error())) } else { Ok(()) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_a_disk_that_goes_out() {
        let mut d = vec![0u8; 40];
        for (bus, removable, want) in [(7, 0, true), (7, 1, true), (12, 0, true), (4, 0, true), (11, 0, false), (17, 0, false), (13, 0, false), (13, 1, true), (8, 0, false), (0, 0, false), (15, 0, false)] {
            d[28] = bus;
            d[10] = removable;
            assert_eq!(external(&d), Some(want), "{bus} {removable}");
        }
        assert_eq!(external(&d[..20]), None);
    }

    #[test]
    fn the_volume_of_a_letter() {
        let drive = std::env::var("SystemDrive").unwrap();
        let root = Windows.root_of(&drive).unwrap();
        // the form of `Volume::root`
        assert!(volumes().unwrap().iter().any(|v| format!("{}\\", v.path).eq_ignore_ascii_case(&root)), "{root}");
        assert_eq!(Windows.root_of("1:"), None);
    }

    #[test]
    fn the_functions_of_windows_are_there() {
        let f = Library::open("fmifs.dll").unwrap();
        assert!(f.get(b"FormatEx\0").is_ok() && f.get(b"NoSuchFunction\0").is_err());
        let v = Library::open("virtdisk.dll").unwrap();
        for n in [&b"OpenVirtualDisk\0"[..], b"AttachVirtualDisk\0", b"GetVirtualDiskPhysicalPath\0"] {
            assert!(v.get(n).is_ok());
        }
        assert!(Library::open("no-such-file-of-conqueror.dll").is_err());
        assert!(system32("Dism.exe").is_file());
    }
}
