//! The files of a rescue: the image, its map `<image>.map` and the record of the source `<image>.cqrescue`. The image is
//! never on the disk that the rescue reads, and it is never a device.
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;

use serde_json::Value;

use super::map::{Map, Place, DONE, MOST_TEXT};
use crate::job::{DiskRef, Fail};

pub fn map_path(image: &Path) -> PathBuf {
    with(image, ".map")
}
pub fn record_path(image: &Path) -> PathBuf {
    with(image, ".cqrescue")
}
fn with(image: &Path, ending: &str) -> PathBuf {
    let mut s = image.as_os_str().to_owned();
    s.push(ending);
    PathBuf::from(s)
}

fn wrong_path(text: &str) -> Fail {
    Fail::protocol(format!("The path of the image {text}."))
}

/// The image of a request: an absolute path to a usual file, in a folder that exists. The folder is the real one, with
/// all links followed.
pub fn image_path(text: &str) -> Result<PathBuf, Fail> {
    let p = Path::new(text);
    if text.starts_with(r"\\.\") || text.starts_with(r"\\?\GLOBALROOT") || text.starts_with("//./") || cfg!(unix) && text.starts_with("/dev/") {
        return Err(wrong_path("is a device"));
    }
    if !p.is_absolute() {
        return Err(wrong_path("is not absolute"));
    }
    let (Some(folder), Some(name)) = (p.parent(), p.file_name()) else { return Err(wrong_path("has no file name")) };
    // a ":" in the name is a stream of another file on NTFS
    if cfg!(windows) && name.to_string_lossy().contains(':') {
        return Err(wrong_path("has a colon in the name"));
    }
    let real = fs::canonicalize(folder)?.join(name);
    for f in [real.clone(), map_path(&real), record_path(&real)] {
        match fs::symlink_metadata(&f) {
            Ok(m) if !m.is_file() => return Err(wrong_path("is a link, a folder or a device")),
            Ok(_) => {}
            Err(e) if e.kind() == io::ErrorKind::NotFound => {}
            Err(e) => return Err(e.into()),
        }
    }
    Ok(real)
}

/// Opens the image for one writer. A second rescue of the same image is refused.
pub fn open_image(path: &Path, new: bool) -> Result<File, Fail> {
    let mut o = OpenOptions::new();
    o.read(true).write(true).create_new(new);
    #[cfg(windows)]
    std::os::windows::fs::OpenOptionsExt::share_mode(&mut o, windows_sys::Win32::Storage::FileSystem::FILE_SHARE_READ);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::custom_flags(&mut o, libc::O_NOFOLLOW);
    let f = o.open(path).map_err(|e| {
        if e.raw_os_error() == Some(32) && cfg!(windows) {
            busy()
        } else if e.kind() == io::ErrorKind::AlreadyExists {
            Fail::new("exists", "A file with this name is there already.")
        } else {
            e.into()
        }
    })?;
    if !f.metadata()?.is_file() {
        return Err(wrong_path("is not a usual file"));
    }
    // SAFETY: the call takes numbers only.
    #[cfg(unix)]
    if unsafe { libc::flock(std::os::fd::AsRawFd::as_raw_fd(&f), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err(busy());
    }
    Ok(f)
}

fn busy() -> Fail {
    Fail::new("locked", "Another program writes to this image.")
}

/// Permits holes in the file. True when the file system has them.
pub fn sparse(f: &File) -> bool {
    #[cfg(windows)]
    {
        use std::os::windows::io::AsRawHandle;
        let mut got = 0u32;
        // SAFETY: the call has no buffers.
        unsafe {
            windows_sys::Win32::System::IO::DeviceIoControl(
                f.as_raw_handle(),
                windows_sys::Win32::System::Ioctl::FSCTL_SET_SPARSE,
                std::ptr::null(),
                0,
                std::ptr::null_mut(),
                0,
                &mut got,
                std::ptr::null_mut(),
            ) != 0
        }
    }
    #[cfg(not(windows))]
    {
        let _ = f;
        true
    }
}

/// True when the two paths are the same file, also through a hard link.
pub fn same_file(a: &Path, b: &Path) -> Result<bool, Fail> {
    let (Some(x), Some(y)) = (file_id(a)?, file_id(b)?) else { return Ok(false) };
    Ok(x == y)
}

#[cfg(windows)]
fn file_id(p: &Path) -> Result<Option<(u64, u64)>, Fail> {
    use std::os::windows::io::AsRawHandle;
    use windows_sys::Win32::Storage::FileSystem::{GetFileInformationByHandle, BY_HANDLE_FILE_INFORMATION};
    let f = match OpenOptions::new().access_mode_zero().open(p) {
        Ok(f) => f,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(e.into()),
    };
    // SAFETY: the structure is numbers only.
    let mut i: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
    // SAFETY: the handle is open and `i` lives.
    if unsafe { GetFileInformationByHandle(f.as_raw_handle(), &mut i) } == 0 {
        return Err(io::Error::last_os_error().into());
    }
    Ok(Some((u64::from(i.dwVolumeSerialNumber), u64::from(i.nFileIndexHigh) << 32 | u64::from(i.nFileIndexLow))))
}

#[cfg(windows)]
trait NoAccess {
    fn access_mode_zero(&mut self) -> &mut Self;
}
#[cfg(windows)]
impl NoAccess for OpenOptions {
    /// An open that reads no data: it also works while another handle refuses writers.
    fn access_mode_zero(&mut self) -> &mut Self {
        std::os::windows::fs::OpenOptionsExt::access_mode(self.read(true), 0)
    }
}

#[cfg(unix)]
fn file_id(p: &Path) -> Result<Option<(u64, u64)>, Fail> {
    use std::os::unix::fs::MetadataExt;
    match fs::metadata(p) {
        Ok(m) => Ok(Some((m.dev(), m.ino()))),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e.into()),
    }
}

fn same_disk() -> Fail {
    Fail::new("same_disk", "The image would be on the disk that Conqueror rescues. Choose a folder on another disk.")
}
fn unknown_disk() -> Fail {
    Fail::new("same_disk", "Conqueror can't tell which disk this folder is on, so it can't prove that it is not the disk to rescue.")
}

/// Refuses a folder on the disk `d`. When the disk of the folder is not known, it refuses also.
#[cfg(windows)]
pub fn refuse_same_disk(folder: &Path, d: &DiskRef) -> Result<(), Fail> {
    use windows_sys::Win32::Storage::FileSystem::{GetDriveTypeW, GetVolumeNameForVolumeMountPointW, GetVolumePathNameW};
    const DRIVE_REMOTE: u32 = 4;
    let full = fs::canonicalize(folder)?;
    let text = full.to_string_lossy().into_owned();
    if let Some(share) = text.strip_prefix(r"\\?\UNC\") {
        // a share of this computer can be on the disk
        let server = share.split('\\').next().unwrap_or("").to_ascii_lowercase();
        let own = std::env::var("COMPUTERNAME").unwrap_or_default().to_ascii_lowercase();
        if ["localhost", "127.0.0.1", "::1", "."].contains(&server.as_str()) || server.split('.').next() == Some(own.as_str()) {
            return Err(unknown_disk());
        }
        return Ok(());
    }
    let w = crate::sys::wide(&text);
    let mut root = vec![0u16; 1024];
    let mut name = vec![0u16; 64];
    // SAFETY: the texts end with 0, and the lengths of the buffers go with them.
    if unsafe { GetVolumePathNameW(w.as_ptr(), root.as_mut_ptr(), root.len() as u32) } == 0 {
        return Err(unknown_disk());
    }
    // SAFETY: the call filled `root` with a text that ends with 0.
    if unsafe { GetDriveTypeW(root.as_ptr()) } == DRIVE_REMOTE {
        return Ok(());
    }
    // SAFETY: as above.
    if unsafe { GetVolumeNameForVolumeMountPointW(root.as_ptr(), name.as_mut_ptr(), name.len() as u32) } == 0 {
        return Err(unknown_disk());
    }
    let name = String::from_utf16_lossy(&name[..name.iter().position(|c| *c == 0).unwrap_or(name.len())]);
    let extents = crate::check::extents(&name);
    if extents.is_empty() {
        return Err(unknown_disk());
    }
    if extents.iter().any(|e| i64::from(e.0) == d.number) {
        return Err(same_disk());
    }
    Ok(())
}

/// The disks under a block device: the device itself, or the disks that a stacked device (LVM, RAID, LUKS) uses.
#[cfg(target_os = "linux")]
fn disks_under(dir: &Path, out: &mut Vec<String>, depth: u32) {
    let Ok(dir) = fs::canonicalize(dir) else { return };
    let slaves: Vec<_> = fs::read_dir(dir.join("slaves")).into_iter().flatten().flatten().collect();
    if !slaves.is_empty() && depth < 8 {
        for s in slaves {
            disks_under(&s.path(), out, depth + 1);
        }
        return;
    }
    let dir = if dir.join("partition").exists() { dir.parent().map(Path::to_path_buf).unwrap_or(dir) } else { dir };
    if let Some(n) = dir.file_name() {
        out.push(n.to_string_lossy().into_owned());
    }
}

#[cfg(target_os = "linux")]
pub fn refuse_same_disk(folder: &Path, d: &DiskRef) -> Result<(), Fail> {
    use std::os::unix::fs::MetadataExt;
    let real = fs::canonicalize(folder)?;
    let source = d.path.strip_prefix("/dev/").ok_or_else(unknown_disk)?;
    let under = |dev: u64| {
        let mut list = Vec::new();
        disks_under(Path::new(&format!("/sys/dev/block/{}:{}", libc::major(dev), libc::minor(dev))), &mut list, 0);
        list
    };
    let mut disks = under(fs::metadata(&real)?.dev());
    if disks.is_empty() {
        // btrfs has its own device numbers, and a network folder has none: the mount tells
        let mounts = fs::read_to_string("/proc/self/mountinfo")?;
        let mut best = (0, String::new(), String::new());
        for line in mounts.lines() {
            let Some((left, right)) = line.split_once(" - ") else { continue };
            let Some(at) = left.split(' ').nth(4).map(|a| a.replace("\\040", " ")) else { continue };
            if real.starts_with(&at) && at.len() >= best.0 {
                let mut r = right.split(' ');
                best = (at.len(), r.next().unwrap_or("").into(), r.next().unwrap_or("").into());
            }
        }
        if matches!(best.1.as_str(), "nfs" | "nfs4" | "cifs" | "smb3" | "tmpfs" | "fuse.sshfs") {
            return Ok(());
        }
        // btrfs can span disks, and the mount names only one of them
        if best.1 == "btrfs" {
            return Err(unknown_disk());
        }
        disks = fs::metadata(&best.2).ok().map(|m| under(m.rdev())).unwrap_or_default();
    }
    if disks.is_empty() {
        return Err(unknown_disk());
    }
    if disks.iter().any(|n| n == source) {
        return Err(same_disk());
    }
    Ok(())
}

#[cfg(not(any(windows, target_os = "linux")))]
pub fn refuse_same_disk(_folder: &Path, _d: &DiskRef) -> Result<(), Fail> {
    Err(unknown_disk())
}

/// The checks of the free space. `size`: the length of the image; `need`: the bytes that the rescue can still write.
pub fn room(size: u64, need: u64, free: u64, fat32: bool) -> Result<(), Fail> {
    if fat32 && size > u64::from(u32::MAX) {
        return Err(Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
    }
    if need > free {
        return Err(Fail::new("no_space", "There isn't enough free space for the image."));
    }
    Ok(())
}

pub fn read_text(path: &Path) -> Result<String, Fail> {
    let mut t = String::new();
    File::open(path)?.take(MOST_TEXT + 1).read_to_string(&mut t)?;
    if t.len() as u64 > MOST_TEXT {
        return Err(Fail::new("damaged", "The map is too large."));
    }
    Ok(t)
}

/// Writes a new file next to `path` and gives it that name, so `path` has the old text or the new text at each time.
pub fn save(path: &Path, text: &str) -> Result<(), Fail> {
    let new = with(path, ".new");
    let _ = fs::remove_file(&new);
    let mut f = OpenOptions::new().write(true).create_new(true).open(&new)?;
    f.write_all(text.as_bytes())?;
    f.sync_all()?;
    drop(f);
    // another program (a virus scanner) can hold the old file for a short time
    let mut tries = 0;
    loop {
        match fs::rename(&new, path) {
            Ok(()) => return Ok(()),
            Err(_) if tries < 40 => tries += 1,
            Err(e) => return Err(e.into()),
        }
        std::thread::sleep(Duration::from_millis(50));
    }
}

pub fn read_record(image: &Path) -> Result<Option<Value>, Fail> {
    let path = record_path(image);
    if fs::symlink_metadata(&path).is_err() {
        return Ok(None);
    }
    serde_json::from_str(&read_text(&path)?).map(Some).map_err(|_| Fail::new("damaged", "The record of the rescue is damaged."))
}

pub fn save_record(image: &Path, record: &Value) -> Result<(), Fail> {
    save(&record_path(image), &record.to_string())
}

/// An image with its map, as `rescue_info`, `rescue_mark` and `rescue_report` use it.
pub struct Saved {
    pub map: Map,
    pub place: Place,
    pub record: Option<Value>,
    pub sector: u64,
}

/// Reads the map and the record of an image that exists, and proves that they belong to the file.
pub fn load(image: &Path) -> Result<Saved, Fail> {
    let length = fs::metadata(image)?.len();
    let record = read_record(image)?;
    let size = record.as_ref().and_then(|r| r["size"].as_u64());
    let sector = record.as_ref().and_then(|r| r["sector"].as_u64()).filter(|s| [512, 1024, 2048, 4096].contains(s)).unwrap_or(512);
    let text = read_text(&map_path(image))?;
    let (map, place) = Map::read(&text, size, sector).map_err(|e| Fail::new("damaged", format!("The map is damaged: {e}.")))?;
    check_length(&map, length)?;
    Ok(Saved { map, place, record, sector })
}

/// An image that is shorter than the last part that the map calls done has lost data.
pub fn check_length(map: &Map, length: u64) -> Result<(), Fail> {
    let done = map.areas().filter(|a| a.2 == DONE).last().map_or(0, |a| a.1);
    if length < done || length > map.size() {
        return Err(Fail::new("damaged", "The image and its map don't have the same size."));
    }
    Ok(())
}
