//! `pc_start::Host` on Windows. NOT TESTED AGAINST A DEVICE: a test never changes a firmware variable or a drive letter of this PC.
use std::io;
use std::path::PathBuf;

use windows_sys::Win32::Storage::FileSystem::{DeleteVolumeMountPointW, GetDiskFreeSpaceExW, GetLogicalDrives, GetVolumeInformationW, SetVolumeMountPointW};
use windows_sys::Win32::System::SystemInformation::{GetNativeSystemInfo, GetSystemDirectoryW, SYSTEM_INFO};

use super::{disk_number, text, volumes, Windows, MOST_DISKS};
use crate::job::Fail;
use crate::sys::wide;
use crate::uefi::Vars;
use crate::write::pc_start::{self, Host, Mounted, Place, Volume, WinHost};
use crate::write::rescue_menu::RescueHost;

impl Host for Windows {
    fn vars(&self) -> Result<Box<dyn Vars>, Fail> {
        crate::uefi_sys::system()
    }
    fn partitions(&self, guid: &[u8; 16]) -> Result<Vec<Place>, Fail> {
        let disks: Vec<String> = (0..MOST_DISKS).map(|n| format!("\\\\.\\PhysicalDrive{n}")).collect();
        Ok(pc_start::places(self, &disks, guid))
    }
    fn windows(&self) -> Option<&dyn WinHost> {
        Some(self)
    }
}

/// A program of System32 by its full path.
pub(super) fn system32(name: &str) -> PathBuf {
    let mut b = [0u16; 260];
    // SAFETY: the buffer has the length that the call gets.
    let n = unsafe { GetSystemDirectoryW(b.as_mut_ptr(), b.len() as u32) };
    // without the folder of Windows no program starts: a name alone could come from any folder
    let dir = if n == 0 || n as usize >= b.len() { "C:\\Windows\\System32".to_string() } else { text(&b) };
    PathBuf::from(dir).join(name)
}

struct Letter {
    /// "S:"
    letter: String,
}
impl Mounted for Letter {
    fn letter(&self) -> &str {
        &self.letter
    }
}
impl Drop for Letter {
    fn drop(&mut self) {
        let path = wide(&format!("{}\\", self.letter));
        // SAFETY: the text ends with 0.
        unsafe { DeleteVolumeMountPointW(path.as_ptr()) };
    }
}

impl WinHost for Windows {
    fn machine(&self) -> u16 {
        // SAFETY: the call fills the structure.
        let arch = unsafe {
            let mut i: SYSTEM_INFO = std::mem::zeroed();
            GetNativeSystemInfo(&mut i);
            i.Anonymous.Anonymous.wProcessorArchitecture
        };
        match arch {
            9 => 0x8664,
            12 => 0xAA64,
            _ => 0x14C,
        }
    }

    fn volume(&self, disk: &str, start: u64) -> Result<Option<Volume>, Fail> {
        let n = disk_number(disk)?;
        let Some(v) = volumes()?.into_iter().find(|v| v.extents.len() == 1 && v.extents[0].0 == n && v.extents[0].1 == start) else { return Ok(None) };
        let root = format!("{}\\", v.path);
        let w = wide(&root);
        let mut fs = [0u16; 64];
        let (mut free, mut all) = (0u64, 0u64);
        // SAFETY: the text ends with 0, and each buffer has the length that the call gets.
        let read = unsafe {
            GetVolumeInformationW(w.as_ptr(), std::ptr::null_mut(), 0, std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut(), fs.as_mut_ptr(), fs.len() as u32) != 0
                && GetDiskFreeSpaceExW(w.as_ptr(), &mut free, &mut all, std::ptr::null_mut()) != 0
        };
        let letter = v.mounts.iter().find(|m| m.len() == 3 && m.ends_with(":\\")).map(|m| m[..2].to_string());
        Ok(Some(Volume { root, fs: if read { text(&fs) } else { String::new() }, free, letter }))
    }

    fn mount(&self, volume: &Volume) -> Result<Box<dyn Mounted>, Fail> {
        let name = wide(&volume.root);
        // SAFETY: the call has no arguments.
        let used = unsafe { GetLogicalDrives() };
        // from Z down to D: a letter that no drive has
        for c in (b'D'..=b'Z').rev().filter(|c| used & (1 << (c - b'A')) == 0) {
            let letter = format!("{}:", c as char);
            let path = wide(&format!("{letter}\\"));
            // SAFETY: both texts end with 0.
            if unsafe { SetVolumeMountPointW(path.as_ptr(), name.as_ptr()) } != 0 {
                return Ok(Box::new(Letter { letter }));
            }
        }
        Err(Fail::new("io", format!("Windows gives the partition no drive letter: {}", io::Error::last_os_error())))
    }

    fn bcdboot(&self) -> PathBuf {
        system32("bcdboot.exe")
    }
    fn bcdedit(&self) -> PathBuf {
        system32("bcdedit.exe")
    }
    fn installer(&self) -> Option<&dyn crate::write::win_usb::Installer> {
        Some(self)
    }
    fn rescue(&self) -> Option<&dyn RescueHost> {
        Some(self)
    }
}

impl RescueHost for Windows {
    fn disks(&self) -> Vec<String> {
        (0..MOST_DISKS).map(|n| format!("\\\\.\\PhysicalDrive{n}")).collect()
    }
    fn label(&self, volume: &Volume) -> String {
        let root = wide(&volume.root);
        let mut name = [0u16; 64];
        // SAFETY: the text ends with 0, and the buffer has the length that the call gets. The other values are not asked for.
        let ok = unsafe { GetVolumeInformationW(root.as_ptr(), name.as_mut_ptr(), name.len() as u32, std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut(), 0) };
        if ok == 0 { String::new() } else { text(&name) }
    }
}
