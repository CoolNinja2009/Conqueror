//! Linux: the file system calls of the copy engine.
use std::ffi::{CString, OsStr, OsString};
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::ffi::{OsStrExt, OsStringExt};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};

pub use super::copy_types::*;

fn cstr(p: &OsStr) -> io::Result<CString> {
    CString::new(p.as_bytes()).map_err(|_| other("The path has a zero byte."))
}
fn check(r: libc::c_int) -> io::Result<()> {
    if r != 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
}

/// An absolute path of a request. None: the text is not an absolute path.
pub fn long(text: &str) -> Option<PathBuf> {
    let names = split_names(text.strip_prefix('/')?, '/')?;
    Some(PathBuf::from(format!("/{}", names.join("/"))))
}
pub fn show(p: &Path) -> String {
    p.to_string_lossy().into_owned()
}
/// The name of the folder of the source `/`.
pub fn root_name(_p: &Path) -> String {
    "Drive".into()
}

fn info_of(m: &fs::Metadata) -> Info {
    let t = m.file_type();
    let kind = if t.is_symlink() {
        Kind::Link
    } else if t.is_dir() {
        Kind::Folder
    } else if t.is_file() {
        Kind::File
    } else {
        Kind::Other
    };
    let ns = |s: i64, n: i64| s.saturating_mul(1_000_000_000).saturating_add(n);
    Info {
        kind,
        size: if kind == Kind::File { m.len() } else { 0 },
        mtime: ns(m.mtime(), m.mtime_nsec()),
        atime: ns(m.atime(), m.atime_nsec()),
        born: 0,
        attrs: m.mode(),
        id: (m.dev(), m.ino()),
        links: m.nlink(),
        sparse: kind == Kind::File && m.blocks().saturating_mul(512) < m.len(),
        uid: m.uid(),
        gid: m.gid(),
    }
}
pub fn stat(p: &Path) -> io::Result<Info> {
    Ok(info_of(&fs::symlink_metadata(p)?))
}
pub fn stat_file(f: &File) -> io::Result<Info> {
    Ok(info_of(&f.metadata()?))
}

/// A source. It never follows a link at the last name.
pub fn open_read(p: &Path) -> io::Result<File> {
    let f = OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(p)?;
    if !f.metadata()?.is_file() {
        return Err(other("This is not a file."));
    }
    Ok(f)
}
/// A part file for reads and writes. `new`: the file must not exist.
pub fn open_part(p: &Path, new: bool) -> io::Result<File> {
    OpenOptions::new().read(true).write(true).create_new(new).mode(0o600).custom_flags(libc::O_NOFOLLOW).open(p)
}
/// A file for reads that go to the disk, not to the cache. The second value is false when the system can't do that.
pub fn open_uncached(p: &Path) -> io::Result<(File, bool)> {
    match OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_DIRECT).open(p) {
        Ok(f) => Ok((f, true)),
        Err(e) if e.raw_os_error() == Some(libc::EINVAL) => {
            let f = open_read(p)?;
            // SAFETY: the calls only take numbers.
            let r = unsafe {
                libc::fsync(f.as_raw_fd());
                libc::posix_fadvise(f.as_raw_fd(), 0, 0, libc::POSIX_FADV_DONTNEED)
            };
            Ok((f, r == 0))
        }
        Err(e) => Err(e),
    }
}

/// Renames a file or a link. Without `replace` a file with the new name makes it fail.
pub fn rename(from: &Path, to: &Path, replace: bool) -> io::Result<()> {
    if replace {
        return fs::rename(from, to);
    }
    let (f, t) = (cstr(from.as_os_str())?, cstr(to.as_os_str())?);
    // SAFETY: both texts end with 0. 1 is RENAME_NOREPLACE.
    let r = unsafe { libc::syscall(libc::SYS_renameat2, libc::AT_FDCWD, f.as_ptr(), libc::AT_FDCWD, t.as_ptr(), 1u32) };
    if r == 0 {
        return Ok(());
    }
    let e = io::Error::last_os_error();
    if !matches!(e.raw_os_error(), Some(libc::EINVAL | libc::ENOSYS | libc::EOPNOTSUPP)) {
        return Err(e);
    }
    match fs::hard_link(from, to) {
        Ok(()) => fs::remove_file(from),
        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => Err(e),
        // neither: a check and a rename
        Err(_) => match fs::symlink_metadata(to) {
            Ok(_) => Err(io::ErrorKind::AlreadyExists.into()),
            Err(e) if e.kind() == io::ErrorKind::NotFound => fs::rename(from, to),
            Err(e) => Err(e),
        },
    }
}

/// The mode. Without `all` the bits for another user or group go away.
pub fn set_mode(p: &Path, mode: u32, all: bool) -> io::Result<()> {
    fs::set_permissions(p, fs::Permissions::from_mode(mode & if all { 0o7777 } else { 0o1777 }))
}
pub fn writable(_p: &Path) -> Option<u32> {
    None
}

/// Removes a source file only when its size and time are still these.
pub fn remove_unchanged(p: &Path, size: u64, mtime: i64) -> io::Result<()> {
    let i = stat(p)?;
    if i.kind != Kind::File || i.size != size || i.mtime != mtime {
        return Err(other("The file changed."));
    }
    fs::remove_file(p)
}
pub fn remove_folder(p: &Path) -> io::Result<()> {
    fs::remove_dir(p)
}
pub fn remove_link(p: &Path) -> io::Result<()> {
    fs::remove_file(p)
}
pub fn read_link(p: &Path) -> io::Result<Vec<u8>> {
    Ok(fs::read_link(p)?.into_os_string().into_vec())
}
pub fn make_link(p: &Path, data: &[u8]) -> io::Result<()> {
    std::os::unix::fs::symlink(OsStr::from_bytes(data), p)
}

/// The access time and the modification time. Linux can't set the time of creation.
pub fn set_times(p: &Path, i: &Info) -> io::Result<()> {
    let spec = |ns: i64| {
        // SAFETY: all zero is a valid value.
        let mut t: libc::timespec = unsafe { std::mem::zeroed() };
        t.tv_sec = ns.div_euclid(1_000_000_000) as _;
        t.tv_nsec = ns.rem_euclid(1_000_000_000) as _;
        t
    };
    let times = [spec(i.atime), spec(i.mtime)];
    let path = cstr(p.as_os_str())?;
    // SAFETY: the path ends with 0, and the array has two values.
    check(unsafe { libc::utimensat(libc::AT_FDCWD, path.as_ptr(), times.as_ptr(), libc::AT_SYMLINK_NOFOLLOW) })
}

/// A file with holes needs no preparation.
pub fn set_sparse(_f: &File) -> io::Result<()> {
    Ok(())
}

/// The extended attributes: `user.*`, and with `all` the others too.
pub fn extras(p: &Path, all: bool) -> io::Result<Vec<Extra>> {
    let path = cstr(p.as_os_str())?;
    let mut list = vec![0u8; 64 * 1024];
    // SAFETY: the buffer has the length of the call.
    let n = unsafe { libc::llistxattr(path.as_ptr(), list.as_mut_ptr().cast(), list.len()) };
    if n < 0 {
        let e = io::Error::last_os_error();
        return if matches!(e.raw_os_error(), Some(libc::ENOTSUP | libc::ENOSYS)) { Ok(Vec::new()) } else { Err(e) };
    }
    let names = list[..n as usize].split(|c| *c == 0).filter(|s| !s.is_empty());
    Ok(names.filter(|s| all || s.starts_with(b"user.")).map(|s| Extra { name: OsString::from_vec(s.to_vec()), size: 0 }).collect())
}
/// Copies one extended attribute, and reads it again.
pub fn copy_extra(from: &Path, to: &Path, name: &OsStr) -> io::Result<()> {
    let (f, t, n) = (cstr(from.as_os_str())?, cstr(to.as_os_str())?, cstr(name)?);
    let get = |path: &CString| -> io::Result<Vec<u8>> {
        let mut b = vec![0u8; 64 * 1024];
        // SAFETY: the buffer has the length of the call.
        let len = unsafe { libc::lgetxattr(path.as_ptr(), n.as_ptr(), b.as_mut_ptr().cast(), b.len()) };
        if len < 0 {
            return Err(io::Error::last_os_error());
        }
        b.truncate(len as usize);
        Ok(b)
    };
    let value = get(&f)?;
    // SAFETY: the buffers live until the call ends.
    check(unsafe { libc::lsetxattr(t.as_ptr(), n.as_ptr(), value.as_ptr().cast(), value.len(), 0) })?;
    if get(&t)? != value {
        return Err(other("The attribute is different."));
    }
    Ok(())
}

/// The extra data `name` of `a` is at `b` too, with the same bytes.
pub fn same_extra(a: &Path, b: &Path, name: &OsStr) -> bool {
    let get = |p: &Path| -> Option<Vec<u8>> {
        let (path, n) = (cstr(p.as_os_str()).ok()?, cstr(name).ok()?);
        let mut v = vec![0u8; 64 * 1024];
        // SAFETY: the buffer has the length of the call.
        let len = unsafe { libc::lgetxattr(path.as_ptr(), n.as_ptr(), v.as_mut_ptr().cast(), v.len()) };
        v.truncate(usize::try_from(len).ok()?);
        Some(v)
    };
    matches!((get(a), get(b)), (Some(x), Some(y)) if x == y)
}

/// The last name of `p`, which exists, is its real name. A vfat or NTFS volume can have a short name for another file.
pub fn named(p: &Path) -> bool {
    let (Some(up), Some(name)) = (p.parent(), p.file_name().and_then(|n| n.to_str())) else { return true };
    if !name.contains('~') {
        return true;
    }
    let want = name.to_uppercase();
    fs::read_dir(up).map_or(true, |d| d.flatten().any(|e| e.file_name().to_string_lossy().to_uppercase() == want))
}

/// Gives the target the owner and the group of the source, as far as the rights permit.
pub fn copy_rights(from: &Path, to: &Path) -> io::Result<()> {
    let i = stat(from)?;
    std::os::unix::fs::lchown(to, Some(i.uid), Some(i.gid))
}

/// Writes the folder of a new name to the disk.
pub fn sync_folder(p: &Path) {
    if let Ok(f) = File::open(p) {
        let _ = f.sync_all();
    }
}

fn mount_text(s: &str) -> PathBuf {
    let b = s.as_bytes();
    let mut out = Vec::new();
    let mut i = 0;
    while i < b.len() {
        // the kernel writes a space as \040
        let digits = (b[i] == b'\\').then(|| s.get(i + 1..i + 4)).flatten();
        match digits.and_then(|d| u8::from_str_radix(d, 8).ok()) {
            Some(c) => {
                out.push(c);
                i += 4;
            }
            None => {
                out.push(b[i]);
                i += 1;
            }
        }
    }
    PathBuf::from(OsString::from_vec(out))
}

/// The disk of a block device, from its number.
fn disk_of(dev: u64) -> Option<(String, bool)> {
    let dir = fs::canonicalize(format!("/sys/dev/block/{}:{}", libc::major(dev), libc::minor(dev))).ok()?;
    let dir = if dir.join("partition").exists() { dir.parent()?.to_path_buf() } else { dir };
    let removable = fs::read_to_string(dir.join("removable")).is_ok_and(|s| s.trim() == "1");
    Some((dir.file_name()?.to_string_lossy().into_owned(), removable))
}

/// The volume of a path that exists.
pub fn volume(p: &Path) -> io::Result<Volume> {
    let real = fs::canonicalize(p)?;
    let dev = fs::metadata(&real)?.dev();
    let mut v = Volume { serial: dev, mount: dev, streams: true, hard_links: true, sparse: true, stable_ids: true, ..Default::default() };
    let path = cstr(real.as_os_str())?;
    // SAFETY: the call fills the structure.
    unsafe {
        let mut s: libc::statvfs = std::mem::zeroed();
        check(libc::statvfs(path.as_ptr(), &mut s))?;
        v.cluster = s.f_frsize as u64;
        v.free = (s.f_bavail as u64).saturating_mul(s.f_frsize as u64);
    }
    let mut source = PathBuf::new();
    let mut best = 0;
    for line in fs::read_to_string("/proc/self/mountinfo").unwrap_or_default().lines() {
        let Some((left, right)) = line.split_once(" - ") else { continue };
        let Some(at) = left.split(' ').nth(4).map(mount_text) else { continue };
        let len = at.as_os_str().len();
        if real.starts_with(&at) && len >= best {
            best = len;
            let mut r = right.split(' ');
            v.fs = r.next().unwrap_or("").to_string();
            source = mount_text(r.next().unwrap_or(""));
        }
    }
    if matches!(v.fs.as_str(), "cifs" | "smb3") {
        v.folds = true;
        v.plain_names = true;
    }
    if matches!(v.fs.as_str(), "vfat" | "msdos" | "exfat") {
        v.streams = false;
        v.hard_links = false;
        v.sparse = false;
    }
    // these file systems give a file another number at each mount
    if matches!(v.fs.as_str(), "vfat" | "msdos" | "exfat" | "cifs" | "smb3" | "fuse.sshfs") {
        v.stable_ids = false;
    }
    // the mark: the number of the device, and the UUID of the file system when it is there
    if let Ok(m) = fs::metadata(&source) {
        let uuid = fs::read_dir("/dev/disk/by-uuid").into_iter().flatten().flatten().find(|e| fs::metadata(e.path()).is_ok_and(|u| u.rdev() == m.rdev() && m.rdev() != 0));
        if let Some(u) = uuid {
            v.serial = xxhash_rust::xxh64::xxh64(u.file_name().as_bytes(), dev);
        }
    }
    // btrfs has its own device numbers: then the device of the mount tells the disk
    let found = disk_of(dev).or_else(|| fs::metadata(&source).ok().and_then(|m| disk_of(m.rdev())));
    match found {
        Some((name, removable)) => {
            v.disk = name;
            v.removable = removable;
        }
        None => v.disk = format!("dev{dev}"),
    }
    v.rules();
    Ok(v)
}

/// The lock of a job folder.
pub fn lock(p: &Path) -> io::Result<File> {
    let f = OpenOptions::new().read(true).write(true).create(true).truncate(false).mode(0o600).open(p)?;
    // SAFETY: the call only takes numbers.
    check(unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) })?;
    Ok(f)
}

/// The local date (year, month, day) of a time in seconds from 1970.
pub fn local_date(secs: i64) -> Option<(u32, u32, u32)> {
    let t = secs as libc::time_t;
    // SAFETY: the call fills the structure.
    unsafe {
        let mut tm: libc::tm = std::mem::zeroed();
        if libc::localtime_r(&t, &mut tm).is_null() {
            return None;
        }
        Some(((tm.tm_year + 1900) as u32, (tm.tm_mon + 1) as u32, tm.tm_mday as u32))
    }
}
