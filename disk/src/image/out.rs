//! The new files of a job. Each one has the name `<name>.part` until all is written and checked. A job removes only the
//! files that it made, and it never replaces a file.
use std::fs::{self, File, OpenOptions};
use std::io;
use std::path::{Path, PathBuf};

use crate::job::Fail;

#[derive(Default)]
pub struct Outputs {
    /// (the `.part` file, the final name).
    made: Vec<(PathBuf, PathBuf)>,
}

pub fn part_of(path: &Path) -> PathBuf {
    let mut s = path.as_os_str().to_owned();
    s.push(".part");
    PathBuf::from(s)
}

fn taken(path: &Path) -> bool {
    path.symlink_metadata().is_ok()
}

fn exists(path: &Path) -> Fail {
    Fail::new("exists", format!("A file with this name is there already: {}", path.display()))
}

impl Outputs {
    /// A new file that gets the name `path` at `commit`.
    pub fn create(&mut self, path: &Path) -> Result<File, Fail> {
        let part = part_of(path);
        if taken(path) {
            return Err(exists(path));
        }
        let f = OpenOptions::new().read(true).write(true).create_new(true).open(&part).map_err(|e| match e.kind() {
            io::ErrorKind::AlreadyExists => exists(&part),
            _ => Fail::from(e),
        })?;
        self.made.push((part, path.to_path_buf()));
        Ok(f)
    }

    /// An error when a file has this name, also when the job does not need the name.
    pub fn free(path: &Path) -> Result<(), Fail> {
        if taken(path) { Err(exists(path)) } else { Ok(()) }
    }

    /// The files under their names of now.
    pub fn parts(&self) -> Vec<PathBuf> {
        self.made.iter().map(|m| m.0.clone()).collect()
    }

    /// The bytes of all files.
    pub fn bytes(&self) -> u64 {
        self.made.iter().filter_map(|m| fs::metadata(&m.0).ok()).map(|m| m.len()).sum()
    }

    /// Gives each file its final name. A name that came after `create` stops it, and no file stays.
    pub fn commit(&mut self) -> Result<(), Fail> {
        for i in 0..self.made.len() {
            let (part, last) = self.made[i].clone();
            if let Err(e) = rename_new(&part, &last) {
                for (_, done) in &self.made[..i] {
                    let _ = fs::remove_file(done);
                }
                return Err(if e.kind() == io::ErrorKind::AlreadyExists { exists(&last) } else { e.into() });
            }
        }
        self.made.clear();
        Ok(())
    }
}

impl Drop for Outputs {
    fn drop(&mut self) {
        for (part, _) in &self.made {
            let _ = fs::remove_file(part);
        }
    }
}

/// The text of a path for Windows, in the form that has no limit of 260 characters, as the standard library uses it.
#[cfg(windows)]
fn wide(p: &Path) -> io::Result<Vec<u16>> {
    use std::os::windows::ffi::OsStrExt;
    let full: Vec<u16> = std::path::absolute(p)?.as_os_str().encode_wide().collect();
    let w = |s: &str| -> Vec<u16> { s.encode_utf16().collect() };
    let (head, rest) = if full.starts_with(&w(r"\\?\")) || full.starts_with(&w(r"\\.\")) {
        (Vec::new(), &full[..])
    } else if full.starts_with(&w(r"\\")) {
        (w(r"\\?\UNC\"), &full[2..])
    } else {
        (w(r"\\?\"), &full[..])
    };
    Ok(head.into_iter().chain(rest.iter().copied()).chain([0]).collect())
}

/// A rename that never replaces a file.
#[cfg(windows)]
pub fn rename_new(from: &Path, to: &Path) -> io::Result<()> {
    let (a, b) = (wide(from)?, wide(to)?);
    // SAFETY: both texts end with 0.
    if unsafe { windows_sys::Win32::Storage::FileSystem::MoveFileW(a.as_ptr(), b.as_ptr()) } == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

#[cfg(unix)]
pub fn rename_new(from: &Path, to: &Path) -> io::Result<()> {
    use std::os::unix::ffi::OsStrExt;
    let c = |p: &Path| std::ffi::CString::new(p.as_os_str().as_bytes()).map_err(|_| io::Error::from(io::ErrorKind::InvalidInput));
    let (a, b) = (c(from)?, c(to)?);
    #[cfg(target_os = "linux")]
    {
        // SAFETY: both texts end with 0. 1 is RENAME_NOREPLACE.
        if unsafe { libc::syscall(libc::SYS_renameat2, libc::AT_FDCWD, a.as_ptr(), libc::AT_FDCWD, b.as_ptr(), 1u32) } == 0 {
            return Ok(());
        }
        let e = io::Error::last_os_error();
        if !matches!(e.raw_os_error(), Some(libc::EINVAL | libc::ENOSYS | libc::EOPNOTSUPP)) {
            return Err(e);
        }
    }
    // a file system without that call: a hard link fails when the name is taken
    match fs::hard_link(from, to) {
        Ok(()) => fs::remove_file(from),
        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => Err(e),
        Err(_) if taken(to) => Err(io::ErrorKind::AlreadyExists.into()),
        Err(_) => fs::rename(from, to),
    }
}

/// The free bytes for a new file in `folder`, and true on FAT32 (a file there is smaller than 4 GiB).
#[cfg(windows)]
pub fn space(folder: &Path) -> Result<(u64, bool), Fail> {
    use windows_sys::Win32::Storage::FileSystem::{GetDiskFreeSpaceExW, GetVolumeInformationW, GetVolumePathNameW};
    let w = wide(folder)?;
    let mut free = 0u64;
    // SAFETY: the text ends with 0, and the call writes one u64.
    if unsafe { GetDiskFreeSpaceExW(w.as_ptr(), &mut free, std::ptr::null_mut(), std::ptr::null_mut()) } == 0 {
        return Err(io::Error::last_os_error().into());
    }
    // the root of a drive in a folder can be as long as the path
    let mut root = vec![0u16; w.len().max(300) + 1];
    let mut name = [0u16; 32];
    // SAFETY: the buffers have the lengths that the calls get.
    let fat = unsafe {
        GetVolumePathNameW(w.as_ptr(), root.as_mut_ptr(), root.len() as u32) != 0
            && GetVolumeInformationW(root.as_ptr(), std::ptr::null_mut(), 0, std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut(), name.as_mut_ptr(), name.len() as u32) != 0
    };
    let name = String::from_utf16_lossy(&name);
    let name = name.trim_end_matches('\0');
    Ok((free, fat && (name == "FAT32" || name == "FAT")))
}

#[cfg(unix)]
pub fn space(folder: &Path) -> Result<(u64, bool), Fail> {
    use std::os::unix::ffi::OsStrExt;
    let c = std::ffi::CString::new(folder.as_os_str().as_bytes()).map_err(|_| Fail::protocol("The folder is not valid."))?;
    // SAFETY: the call fills the value or fails.
    let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
    // SAFETY: the text ends with 0.
    if unsafe { libc::statvfs(c.as_ptr(), &mut s) } != 0 {
        return Err(io::Error::last_os_error().into());
    }
    #[cfg(target_os = "linux")]
    let fat = {
        // SAFETY: as above.
        let mut f: libc::statfs = unsafe { std::mem::zeroed() };
        // SAFETY: as above.
        (unsafe { libc::statfs(c.as_ptr(), &mut f) }) == 0 && f.f_type as u64 == 0x4d44
    };
    #[cfg(not(target_os = "linux"))]
    let fat = false;
    Ok(((s.f_bavail as u64).saturating_mul(s.f_frsize as u64), fat))
}
