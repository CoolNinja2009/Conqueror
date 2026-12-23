//! A disk as the source of `image_make` and `image_compare`: its identity, the shadow copies in the place of partitions,
//! and the lock of the other mounted volumes. Nothing here opens a source for writing.
use std::fs::File;
use std::io;
use std::path::Path;
use std::sync::Arc;

use crate::dev::{read_exact_at, Dev, FileDev};
use crate::job::{DiskRef, Fail};
use crate::sys;

/// A partition of the source: (number, start, length).
pub type Part = (u32, u64, u64);

/// The disk with the content of some ranges from other devices.
pub struct Overlay {
    disk: Arc<dyn Dev>,
    /// (start on the disk, length, device), sorted and without overlap.
    volumes: Vec<(u64, u64, Arc<dyn Dev>)>,
}

impl Overlay {
    /// `list` has (partition, its device). A device can be a little shorter than its partition: the rest is from the disk.
    pub fn new(disk: Arc<dyn Dev>, list: Vec<(Part, Arc<dyn Dev>)>) -> Result<Overlay, Fail> {
        let mut volumes: Vec<(u64, u64, Arc<dyn Dev>)> =
            list.into_iter().map(|((_, start, length), dev)| (start, length.min(dev.size()), dev)).collect();
        volumes.sort_by_key(|v| v.0);
        if volumes.windows(2).any(|w| w[0].0 + w[0].1 > w[1].0) {
            return Err(Fail::protocol("Two volumes of the request are on top of each other."));
        }
        Ok(Overlay { disk, volumes })
    }
}

impl Dev for Overlay {
    fn size(&self) -> u64 {
        self.disk.size()
    }
    fn sector(&self) -> u32 {
        self.disk.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let mut done = 0;
        while done < buf.len() {
            let at = offset + done as u64;
            let left = (buf.len() - done) as u64;
            let next = self.volumes.iter().find(|v| v.0 + v.1 > at);
            let (n, from) = match next {
                Some((start, length, dev)) if *start <= at => ((start + length - at).min(left), Some((dev, at - start))),
                Some((start, ..)) => ((start - at).min(left), None),
                None => (left, None),
            };
            let out = &mut buf[done..done + n as usize];
            match from {
                Some((dev, inside)) => dev.read_at(inside, out)?,
                None => self.disk.read_at(at, out)?,
            }
            done += n as usize;
        }
        Ok(())
    }
}

/// A path that can stand for a partition of a real disk: a shadow copy of Windows, or a device of Linux.
pub fn volume_path(path: &str) -> bool {
    if cfg!(windows) {
        let number = path.strip_prefix(r"\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy");
        number.is_some_and(|n| !n.is_empty() && n.len() <= 9 && n.bytes().all(|c| c.is_ascii_digit()))
    } else {
        path.strip_prefix("/dev/").is_some_and(|n| !n.is_empty() && !n.contains("..") && !n.contains('\0'))
    }
}

/// The partitions that the lock is for: those that the image reads from the disk itself.
pub fn to_lock(parts: &[Part], volumes: &[u32], only: Option<&[u32]>) -> Vec<Part> {
    parts.iter().copied().filter(|p| p.0 != 0 && !volumes.contains(&p.0) && only.is_none_or(|o| o.contains(&p.0))).collect()
}

struct VolumeDev {
    file: File,
    size: u64,
    sector: u32,
}
impl Dev for VolumeDev {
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

/// Opens a shadow copy or a drive for reading.
#[cfg(windows)]
pub fn open_volume(path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
    use std::os::windows::io::AsRawHandle;
    use windows_sys::Win32::System::Ioctl::{FSCTL_ALLOW_EXTENDED_DASD_IO, IOCTL_DISK_GET_LENGTH_INFO};
    use windows_sys::Win32::System::IO::DeviceIoControl;
    let file = File::open(path)?;
    let mut got = 0u32;
    let mut size = 0u64;
    // SAFETY: the calls write at most 8 bytes into `size`.
    let ok = unsafe {
        DeviceIoControl(file.as_raw_handle(), FSCTL_ALLOW_EXTENDED_DASD_IO, std::ptr::null(), 0, std::ptr::null_mut(), 0, &mut got, std::ptr::null_mut());
        DeviceIoControl(file.as_raw_handle(), IOCTL_DISK_GET_LENGTH_INFO, std::ptr::null(), 0, (&raw mut size).cast(), 8, &mut got, std::ptr::null_mut())
    };
    if ok == 0 {
        // a file of a test has its length; a CD drive has none, and the caller takes the size from the disc
        size = file.metadata().ok().filter(|m| m.is_file()).map_or(u64::MAX, |m| m.len());
    }
    Ok(Arc::new(VolumeDev { file, size, sector }))
}

#[cfg(unix)]
pub fn open_volume(path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
    use std::io::Seek;
    let mut file = File::open(path)?;
    let size = file.seek(io::SeekFrom::End(0))?;
    Ok(Arc::new(VolumeDev { file, size, sector }))
}

/// The disk of a request. An image in the place of a disk is only for processes without rights.
pub fn open_disk(d: &DiskRef) -> Result<Arc<dyn Dev>, Fail> {
    match &d.image {
        Some((path, sector)) => Ok(Arc::new(FileDev::open(path, *sector)?)),
        None => sys::open_disk(d),
    }
}

/// What holds the locks, and the partitions that are mounted and not locked.
#[derive(Default)]
pub struct Locks {
    _held: Vec<Box<dyn std::any::Any>>,
    pub live: Vec<u32>,
    pub locked: Vec<u32>,
}

fn locked(drive: &str) -> Fail {
    Fail::new("locked", format!("{drive} is in use, so Conqueror can't lock it. Close the programs that use it, or let the image go on while it's in use."))
}

/// With `lock`, each mounted volume of `parts` gets a lock, and one that can't ends the job. Without, they are `live`.
/// `target` is the folder of the new image: its volume can't get a lock.
#[cfg(windows)]
pub fn lock_volumes(d: &DiskRef, parts: &[Part], lock: bool, target: Option<&Path>) -> Result<Locks, Fail> {
    let mut out = Locks::default();
    if d.image.is_some() || parts.is_empty() {
        return Ok(out);
    }
    let target = target.and_then(win::volume_of);
    for v in win::volumes(d.number) {
        let Some(p) = parts.iter().find(|p| p.1 == v.start) else { continue };
        if !v.mounted {
            continue;
        }
        if !lock {
            out.live.push(p.0);
            continue;
        }
        if target.as_deref() == Some(v.name.as_str()) {
            return Err(Fail::new("locked", format!("The image would go to {}, which it also copies. Choose another drive.", v.drive)));
        }
        let held = win::lock(&v.name).map_err(|_| locked(&v.drive))?;
        out._held.push(Box::new(held));
        out.locked.push(p.0);
    }
    Ok(out)
}

#[cfg(windows)]
mod win {
    use std::path::Path;

    use windows_sys::Win32::Foundation::{GENERIC_READ, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::Storage::FileSystem::{
        FindFirstVolumeW, FindNextVolumeW, FindVolumeClose, GetVolumeInformationW, GetVolumeNameForVolumeMountPointW, GetVolumePathNameW,
        GetVolumePathNamesForVolumeNameW,
    };
    use windows_sys::Win32::System::Ioctl::FSCTL_LOCK_VOLUME;

    use crate::sys::{ioctl, open, wide, Handle};

    const IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: u32 = 0x0056_0000;

    pub struct Volume {
        /// `\\?\Volume{...}\`
        pub name: String,
        pub drive: String,
        pub start: u64,
        pub mounted: bool,
    }

    fn text(b: &[u16]) -> String {
        String::from_utf16_lossy(&b[..b.iter().position(|c| *c == 0).unwrap_or(b.len())])
    }

    /// The volumes that are on the disk `number` only.
    pub fn volumes(number: i64) -> Vec<Volume> {
        let mut list = Vec::new();
        let mut name = [0u16; 128];
        // SAFETY: the buffer has the length that the call gets.
        let find = unsafe { FindFirstVolumeW(name.as_mut_ptr(), name.len() as u32) };
        if find == INVALID_HANDLE_VALUE {
            return list;
        }
        loop {
            let full = text(&name);
            if let Ok(h) = open(full.trim_end_matches('\\'), 0, 0) {
                let mut b = [0u8; 8 + 24 * 8];
                if ioctl(&h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, &[], &mut b).is_ok() {
                    let count = u32::from_le_bytes([b[0], b[1], b[2], b[3]]);
                    let disk = u32::from_le_bytes([b[8], b[9], b[10], b[11]]);
                    let start = u64::from_le_bytes(b[16..24].try_into().unwrap_or_default());
                    if count == 1 && i64::from(disk) == number {
                        list.push(volume(&full, start));
                    }
                }
            }
            // SAFETY: as above.
            if unsafe { FindNextVolumeW(find, name.as_mut_ptr(), name.len() as u32) } == 0 {
                break;
            }
        }
        // SAFETY: the handle of the search, one time.
        unsafe { FindVolumeClose(find) };
        list
    }

    fn volume(name: &str, start: u64) -> Volume {
        let w = wide(name);
        let mut paths = [0u16; 300];
        let mut n = 0;
        let mut fs = [0u16; 32];
        // SAFETY: each buffer has the length that its call gets, and `w` ends with 0.
        let mounted = unsafe {
            GetVolumePathNamesForVolumeNameW(w.as_ptr(), paths.as_mut_ptr(), paths.len() as u32, &mut n);
            GetVolumeInformationW(w.as_ptr(), std::ptr::null_mut(), 0, std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut(), fs.as_mut_ptr(), fs.len() as u32) != 0
        };
        let path = text(&paths);
        let drive = if path.is_empty() { "A volume without a drive letter".to_string() } else { format!("Drive {}", path.trim_end_matches('\\')) };
        Volume { name: name.to_string(), drive, start, mounted }
    }

    /// The name of the volume that holds `folder`.
    pub fn volume_of(folder: &Path) -> Option<String> {
        let w = wide(&std::path::absolute(folder).ok()?.to_string_lossy());
        let mut mount = [0u16; 300];
        let mut name = [0u16; 128];
        // SAFETY: each buffer has the length that its call gets, and the texts end with 0.
        let ok = unsafe {
            GetVolumePathNameW(w.as_ptr(), mount.as_mut_ptr(), mount.len() as u32) != 0
                && GetVolumeNameForVolumeMountPointW(mount.as_ptr(), name.as_mut_ptr(), name.len() as u32) != 0
        };
        ok.then(|| text(&name))
    }

    /// A lock of the volume until the handle closes. It never dismounts.
    pub fn lock(name: &str) -> std::io::Result<Handle> {
        let h = open(name.trim_end_matches('\\'), GENERIC_READ, 0)?;
        ioctl(&h, FSCTL_LOCK_VOLUME, &[], &mut [])?;
        Ok(h)
    }
}

#[cfg(unix)]
pub fn lock_volumes(d: &DiskRef, parts: &[Part], lock: bool, _target: Option<&Path>) -> Result<Locks, Fail> {
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    let mut out = Locks::default();
    if d.image.is_some() || parts.is_empty() {
        return Ok(out);
    }
    let Some(disk) = d.path.strip_prefix("/dev/").filter(|n| !n.contains('/') && !n.contains("..")) else { return Ok(out) };
    let mounts = std::fs::read_to_string("/proc/self/mountinfo").unwrap_or_default();
    for entry in std::fs::read_dir(format!("/sys/class/block/{disk}"))?.flatten() {
        let start = sys::sys_text(&entry.path(), "start").and_then(|s| s.parse::<u64>().ok());
        let Some(p) = start.and_then(|s| parts.iter().find(|p| p.1 == s.saturating_mul(512))) else { continue };
        let name = entry.file_name();
        let device = format!("/dev/{}", name.to_string_lossy());
        let rdev = std::fs::metadata(&device)?.rdev();
        let number = format!("{}:{}", libc::major(rdev), libc::minor(rdev));
        let mounted = mounts.lines().any(|l| l.split_whitespace().nth(2) == Some(number.as_str()));
        if !lock {
            if mounted {
                out.live.push(p.0);
            }
            continue;
        }
        let held = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_EXCL).open(&device).map_err(|_| locked(&device))?;
        out._held.push(Box::new(held));
        out.locked.push(p.0);
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::dev::MemDev;

    #[test]
    fn only_the_partitions_that_the_disk_gives_get_a_lock() {
        let parts = [(1, 0, 10), (2, 10, 10), (3, 20, 10)];
        let numbers = |l: Vec<Part>| l.iter().map(|p| p.0).collect::<Vec<_>>();
        assert_eq!(numbers(to_lock(&parts, &[], None)), [1, 2, 3]);
        assert_eq!(numbers(to_lock(&parts, &[2], None)), [1, 3]);
        assert_eq!(numbers(to_lock(&parts, &[2], Some(&[2, 3]))), [3]);
        // a disk without a table is partition 0, which has no volume of its own
        assert!(to_lock(&[(0, 0, 30)], &[], None).is_empty());
    }

    #[test]
    fn a_volume_path_is_a_shadow_copy_or_a_device() {
        let good = if cfg!(windows) { r"\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy12" } else { "/dev/sda1" };
        assert!(volume_path(good));
        for bad in ["", "C:\\file", r"\\.\PhysicalDrive0", r"\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy1\x", r"\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy", "/dev/../etc/shadow", "/etc/shadow"] {
            assert!(!volume_path(bad), "{bad}");
        }
    }

    #[test]
    fn two_volumes_cannot_be_on_top_of_each_other() {
        let disk: Arc<dyn Dev> = Arc::new(MemDev(vec![0; 4096], 512));
        let volume: Arc<dyn Dev> = Arc::new(MemDev(vec![1; 1024], 512));
        assert!(Overlay::new(disk.clone(), vec![((1, 0, 1024), volume.clone()), ((2, 512, 1024), volume.clone())]).is_err());
        let o = Overlay::new(disk, vec![((1, 512, 2048), volume)]).ok().unwrap();
        let mut all = vec![9; 4096];
        o.read_at(0, &mut all).unwrap();
        assert!(all[..512].iter().all(|b| *b == 0) && all[512..1536].iter().all(|b| *b == 1) && all[1536..].iter().all(|b| *b == 0));
    }
}
