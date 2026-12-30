//! Windows: the file system calls of the copy engine. All paths have the `\\?\` prefix, so long names and names that end with a dot work.
use std::ffi::{OsStr, OsString};
use std::fs::{File, OpenOptions};
use std::io;
use std::os::windows::ffi::{OsStrExt, OsStringExt};
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::{AsRawHandle, FromRawHandle};
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};

use windows_sys::Win32::Foundation::{LocalFree, FILETIME, GENERIC_READ, GENERIC_WRITE, HANDLE, INVALID_HANDLE_VALUE, SYSTEMTIME};
use windows_sys::Win32::Security::Authorization::{GetNamedSecurityInfoW, SetNamedSecurityInfoW, SE_FILE_OBJECT};
use windows_sys::Win32::Security::{ACL, DACL_SECURITY_INFORMATION, GROUP_SECURITY_INFORMATION, OWNER_SECURITY_INFORMATION, PSECURITY_DESCRIPTOR, PSID};
use windows_sys::Win32::Globalization::{CompareStringOrdinal, CSTR_EQUAL};
use windows_sys::Win32::Storage::FileSystem::*;
use windows_sys::Win32::System::Time::{FileTimeToSystemTime, SystemTimeToTzSpecificLocalTime};
use windows_sys::Win32::System::IO::DeviceIoControl;

pub use super::copy_types::*;

const FSCTL_GET_REPARSE_POINT: u32 = 0x0009_00A8;
const FSCTL_SET_REPARSE_POINT: u32 = 0x0009_00A4;
const FSCTL_SET_SPARSE: u32 = 0x0009_00C4;
const IOCTL_STORAGE_GET_DEVICE_NUMBER: u32 = 0x002D_1080;
const TAG_LINK: u32 = 0xA000_000C;
const TAG_MOUNT: u32 = 0xA000_0003;
const DIRECTORY: u32 = 0x10;
const REPARSE: u32 = 0x400;
pub const SPARSE: u32 = 0x200;
pub const ENCRYPTED: u32 = 0x4000;
const READONLY: u32 = 1;
/// The attributes that a copy keeps: read-only, hidden, system, archive, temporary, not indexed.
const KEPT: u32 = 0x2127;
const EPOCH: i64 = 116_444_736_000_000_000;

fn wide(p: &OsStr) -> Vec<u16> {
    p.encode_wide().chain([0]).collect()
}
fn check(ok: i32) -> io::Result<()> {
    if ok == 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
}

/// An absolute path of a request, in the form `\\?\`. None: the text is not an absolute path of a file or folder.
pub fn long(text: &str) -> Option<PathBuf> {
    let t = text.replace('/', "\\");
    let (prefix, rest) = if let Some(r) = t.strip_prefix("\\\\?\\") {
        if let Some(u) = r.strip_prefix("UNC\\") {
            unc(u)?
        } else {
            let (first, rest) = r.split_once('\\').unwrap_or((r, ""));
            let drive = first.len() == 2 && first.ends_with(':') && first.as_bytes()[0].is_ascii_alphabetic();
            if !drive && !first.starts_with("Volume{") && first != "GLOBALROOT" {
                return None;
            }
            (format!("\\\\?\\{first}\\"), rest)
        }
    } else if let Some(u) = t.strip_prefix("\\\\") {
        if u.starts_with('.') || u.starts_with('?') {
            return None;
        }
        unc(u)?
    } else {
        let b = t.as_bytes();
        if b.len() < 3 || !b[0].is_ascii_alphabetic() || b[1] != b':' || b[2] != b'\\' {
            return None;
        }
        (format!("\\\\?\\{}\\", &t[..2]), &t[3..])
    };
    let names = split_names(rest, '\\')?;
    Some(PathBuf::from(prefix + &names.join("\\")))
}
fn unc(u: &str) -> Option<(String, &str)> {
    let mut parts = u.splitn(3, '\\');
    let (server, share) = (parts.next().filter(|s| !s.is_empty())?, parts.next().filter(|s| !s.is_empty())?);
    Some((format!("\\\\?\\UNC\\{server}\\{share}\\"), parts.next().unwrap_or("")))
}

/// The path for a person: without the prefix.
pub fn show(p: &Path) -> String {
    let s = p.to_string_lossy();
    if let Some(u) = s.strip_prefix("\\\\?\\UNC\\") {
        format!("\\\\{u}")
    } else {
        match s.strip_prefix("\\\\?\\") {
            Some(r) if r.as_bytes().get(1) == Some(&b':') => r.to_string(),
            _ => s.into_owned(),
        }
    }
}

/// The name of the folder of a source that is a root: `Drive D`, or the name of the share.
pub fn root_name(p: &Path) -> String {
    let s = show(p);
    let b = s.as_bytes();
    if b.len() >= 2 && b[1] == b':' {
        return format!("Drive {}", (b[0] as char).to_ascii_uppercase());
    }
    s.trim_end_matches('\\').rsplit('\\').next().filter(|n| !n.is_empty() && !n.contains(['{', ':', '?'])).unwrap_or("Drive").to_string()
}

fn raw(p: &Path, access: u32, share: u32, create: u32, flags: u32) -> io::Result<File> {
    let w = wide(p.as_os_str());
    // SAFETY: `w` ends with 0, and the File owns the handle.
    unsafe {
        let h = CreateFileW(w.as_ptr(), access, share, null(), create, flags, null_mut());
        if h == INVALID_HANDLE_VALUE {
            return Err(io::Error::last_os_error());
        }
        Ok(File::from_raw_handle(h as _))
    }
}
const ALL: u32 = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
const NOFOLLOW: u32 = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;

fn ns(t: FILETIME) -> i64 {
    let v = (i64::from(t.dwHighDateTime) << 32) | i64::from(t.dwLowDateTime);
    if v == 0 { 0 } else { v.saturating_sub(EPOCH).saturating_mul(100) }
}

/// The volume of an open file: its GUID path and its serial number. A clone of a drive has the same serial number, but
/// another GUID path. A share of the network has no GUID path.
fn volume_of(h: HANDLE, serial: u64) -> u64 {
    let mut name = [0u16; 1024];
    // SAFETY: the buffer lives until the call ends.
    let n = unsafe { GetFinalPathNameByHandleW(h, name.as_mut_ptr(), name.len() as u32, VOLUME_NAME_GUID) } as usize;
    let text = String::from_utf16_lossy(&name[..if n < name.len() { n } else { 0 }]);
    match text.find('}') {
        Some(end) => xxhash_rust::xxh64::xxh64(text[..=end].to_ascii_lowercase().as_bytes(), serial),
        None => serial,
    }
}

/// The number of an open file. ReFS has numbers of 128 bits, and only `FileIdInfo` gives them.
fn number_of(h: HANDLE, old: u64) -> u64 {
    // SAFETY: the structure lives until the call ends.
    let id = unsafe {
        let mut i: FILE_ID_INFO = std::mem::zeroed();
        if GetFileInformationByHandleEx(h, FileIdInfo, (&raw mut i).cast(), size_of::<FILE_ID_INFO>() as u32) == 0 {
            return old;
        }
        i.FileId.Identifier
    };
    short_id(u128::from_le_bytes(id))
}

/// A number of 128 bits in 64 bits. All zeros and all ones stay what they are: they tell nothing.
fn short_id(id: u128) -> u64 {
    if id == u128::MAX {
        return u64::MAX;
    }
    match u64::try_from(id) {
        Ok(small) => small,
        Err(_) => xxhash_rust::xxh64::xxh64(&id.to_le_bytes(), 0),
    }
}

fn info_of(f: &File) -> io::Result<Info> {
    let h = f.as_raw_handle() as HANDLE;
    // SAFETY: the structures live until the calls end.
    let (b, tag) = unsafe {
        let mut b: BY_HANDLE_FILE_INFORMATION = std::mem::zeroed();
        check(GetFileInformationByHandle(h, &mut b))?;
        let mut tag: FILE_ATTRIBUTE_TAG_INFO = std::mem::zeroed();
        if b.dwFileAttributes & REPARSE != 0 {
            check(GetFileInformationByHandleEx(h, FileAttributeTagInfo, (&raw mut tag).cast(), size_of::<FILE_ATTRIBUTE_TAG_INFO>() as u32))?;
        }
        (b, tag.ReparseTag)
    };
    let kind = if tag == TAG_LINK || tag == TAG_MOUNT {
        Kind::Link
    } else if b.dwFileAttributes & DIRECTORY != 0 {
        Kind::Folder
    } else {
        Kind::File
    };
    Ok(Info {
        kind,
        size: if kind == Kind::File { (u64::from(b.nFileSizeHigh) << 32) | u64::from(b.nFileSizeLow) } else { 0 },
        mtime: ns(b.ftLastWriteTime),
        atime: ns(b.ftLastAccessTime),
        born: ns(b.ftCreationTime),
        attrs: b.dwFileAttributes,
        id: (volume_of(h, u64::from(b.dwVolumeSerialNumber)), number_of(h, (u64::from(b.nFileIndexHigh) << 32) | u64::from(b.nFileIndexLow))),
        links: u64::from(b.nNumberOfLinks),
        sparse: b.dwFileAttributes & SPARSE != 0,
        uid: 0,
        gid: 0,
    })
}

pub fn stat(p: &Path) -> io::Result<Info> {
    info_of(&raw(p, FILE_READ_ATTRIBUTES, ALL, OPEN_EXISTING, NOFOLLOW)?)
}
pub fn stat_file(f: &File) -> io::Result<Info> {
    info_of(f)
}

/// A source. Other programs can read, write and delete it at the same time.
pub fn open_read(p: &Path) -> io::Result<File> {
    raw(p, GENERIC_READ, ALL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN)
}
/// A part file for reads and writes. `new`: the file must not exist.
pub fn open_part(p: &Path, new: bool) -> io::Result<File> {
    let (create, flags) = if new { (CREATE_NEW, 0) } else { (OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT) };
    raw(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, create, flags)
}
/// A file for reads that go to the disk, not to the cache. The second value is false when the system can't do that.
pub fn open_uncached(p: &Path) -> io::Result<(File, bool)> {
    match raw(p, GENERIC_READ, ALL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN) {
        Ok(f) => Ok((f, true)),
        // ERROR_INVALID_PARAMETER
        Err(e) if e.raw_os_error() == Some(87) => Ok((open_read(p)?, false)),
        Err(e) => Err(e),
    }
}

/// Renames a file or a link. Without `replace` a file with the new name makes it fail.
pub fn rename(from: &Path, to: &Path, replace: bool) -> io::Result<()> {
    rename_with(from, to, if replace { MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH } else { MOVEFILE_WRITE_THROUGH })
}
/// The same without a wait for the drive. The caller flushes the drive after a group of files.
pub fn rename_soon(from: &Path, to: &Path, replace: bool) -> io::Result<()> {
    rename_with(from, to, if replace { MOVEFILE_REPLACE_EXISTING } else { 0 })
}
fn rename_with(from: &Path, to: &Path, flags: u32) -> io::Result<()> {
    let (f, t) = (wide(from.as_os_str()), wide(to.as_os_str()));
    // SAFETY: both texts end with 0.
    check(unsafe { MoveFileExW(f.as_ptr(), t.as_ptr(), flags) })
}

pub fn set_attrs(p: &Path, attrs: u32) -> io::Result<()> {
    let kept = attrs & KEPT;
    let w = wide(p.as_os_str());
    // SAFETY: `w` ends with 0.
    check(unsafe { SetFileAttributesW(w.as_ptr(), if kept == 0 { 0x80 } else { kept }) })
}
pub fn is_read_only(i: &Info) -> bool {
    i.attrs & READONLY != 0
}
/// Removes the read-only attribute. It gives the attributes from before.
pub fn writable(p: &Path) -> Option<u32> {
    let i = stat(p).ok()?;
    if i.attrs & READONLY == 0 {
        return None;
    }
    set_attrs(p, i.attrs & !READONLY).ok()?;
    Some(i.attrs)
}

/// Removes a source file only when its size and time are still these. No program can write it between the check and the removal.
pub fn remove_unchanged(p: &Path, size: u64, mtime: i64) -> io::Result<()> {
    let attrs = writable(p);
    let result = (|| {
        let f = raw(p, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, OPEN_EXISTING, NOFOLLOW)?;
        let i = info_of(&f)?;
        if i.kind != Kind::File || i.size != size || i.mtime != mtime {
            return Err(other("The file changed."));
        }
        let d = FILE_DISPOSITION_INFO { DeleteFile: true };
        // SAFETY: the structure lives until the call ends.
        check(unsafe { SetFileInformationByHandle(f.as_raw_handle() as HANDLE, FileDispositionInfo, (&raw const d).cast(), size_of::<FILE_DISPOSITION_INFO>() as u32) })
    })();
    if result.is_err() {
        if let Some(a) = attrs {
            let _ = set_attrs(p, a);
        }
    }
    result
}
/// Removes an empty folder, or a link without its target.
pub fn remove_folder(p: &Path) -> io::Result<()> {
    let attrs = writable(p);
    std::fs::remove_dir(p).inspect_err(|_| {
        if let Some(a) = attrs {
            let _ = set_attrs(p, a);
        }
    })
}
pub fn remove_link(p: &Path) -> io::Result<()> {
    if stat(p)?.attrs & DIRECTORY != 0 { std::fs::remove_dir(p) } else { std::fs::remove_file(p) }
}

/// The data of a link or a junction.
pub fn read_link(p: &Path) -> io::Result<Vec<u8>> {
    let f = raw(p, FILE_READ_ATTRIBUTES, ALL, OPEN_EXISTING, NOFOLLOW)?;
    let folder = info_of(&f)?.attrs & DIRECTORY != 0;
    let mut b = vec![0u8; 16 * 1024 + 1];
    let mut got = 0u32;
    // SAFETY: the buffer lives until the call ends.
    check(unsafe { DeviceIoControl(f.as_raw_handle() as HANDLE, FSCTL_GET_REPARSE_POINT, null(), 0, b[1..].as_mut_ptr().cast(), 16 * 1024, &mut got, null_mut()) })?;
    b[0] = u8::from(folder);
    b.truncate(1 + got as usize);
    Ok(b)
}
/// Makes a link from the data of `read_link`. The path must not exist.
pub fn make_link(p: &Path, data: &[u8]) -> io::Result<()> {
    let (&folder, data) = data.split_first().ok_or_else(|| other("The link has no data."))?;
    let set = || -> io::Result<()> {
        if folder != 0 {
            std::fs::create_dir(p)?;
        } else {
            File::create_new(p)?;
        }
        let f = raw(p, GENERIC_WRITE, ALL, OPEN_EXISTING, NOFOLLOW)?;
        let mut got = 0u32;
        // SAFETY: the buffer lives until the call ends.
        let r = check(unsafe { DeviceIoControl(f.as_raw_handle() as HANDLE, FSCTL_SET_REPARSE_POINT, data.as_ptr().cast(), data.len() as u32, null_mut(), 0, &mut got, null_mut()) });
        drop(f);
        r.inspect_err(|_| {
            let _ = if folder != 0 { std::fs::remove_dir(p) } else { std::fs::remove_file(p) };
        })
    };
    let first = match set() {
        Ok(()) => return Ok(()),
        Err(e) => e,
    };
    // without the right for links: a symbolic link can still come with the developer mode
    let tag = data.get(..4).map(|t| u32::from_le_bytes(t.try_into().unwrap_or_default()));
    if tag != Some(TAG_LINK) || data.len() < 20 {
        return Err(first);
    }
    let n = |at: usize| usize::from(u16::from_le_bytes([data[at], data[at + 1]]));
    // the print name: the form that a person wrote
    let (off, len) = (20 + n(12), n(14));
    let text = data.get(off..off + len).filter(|t| !t.is_empty()).ok_or(first)?;
    let target: Vec<u16> = text.as_chunks::<2>().0.iter().map(|c| u16::from_le_bytes([c[0], c[1]])).chain([0]).collect();
    let w = wide(p.as_os_str());
    let flags = u32::from(folder != 0) | 2;
    // SAFETY: both texts end with 0.
    if !unsafe { CreateSymbolicLinkW(w.as_ptr(), target.as_ptr(), flags) } {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

pub fn set_times(p: &Path, i: &Info) -> io::Result<()> {
    let f = raw(p, FILE_WRITE_ATTRIBUTES, ALL, OPEN_EXISTING, NOFOLLOW)?;
    let time = |ns: i64| -> FILETIME {
        let v = ns / 100 + EPOCH;
        FILETIME { dwLowDateTime: v as u32, dwHighDateTime: (v >> 32) as u32 }
    };
    let (born, atime, mtime) = (time(i.born), time(i.atime), time(i.mtime));
    let opt = |ns: i64, t: &FILETIME| if ns == 0 { null() } else { t as *const FILETIME };
    // the time of a change is always known: 0 is the start of 1970, which files from some archives have
    // SAFETY: the times live until the call ends.
    check(unsafe { SetFileTime(f.as_raw_handle() as HANDLE, opt(i.born, &born), opt(i.atime, &atime), &mtime) })
}

pub fn set_sparse(f: &File) -> io::Result<()> {
    let mut got = 0u32;
    // SAFETY: the call has no buffers.
    check(unsafe { DeviceIoControl(f.as_raw_handle() as HANDLE, FSCTL_SET_SPARSE, null(), 0, null_mut(), 0, &mut got, null_mut()) })
}

/// The alternate data streams of a file or folder.
pub fn extras(p: &Path, _all: bool) -> io::Result<Vec<Extra>> {
    let w = wide(p.as_os_str());
    let mut out = Vec::new();
    // SAFETY: `d` lives until FindClose.
    unsafe {
        let mut d: WIN32_FIND_STREAM_DATA = std::mem::zeroed();
        let h = FindFirstStreamW(w.as_ptr(), FindStreamInfoStandard, (&raw mut d).cast(), 0);
        if h == INVALID_HANDLE_VALUE {
            let e = io::Error::last_os_error();
            // no more streams, or a file system without streams
            return if matches!(e.raw_os_error(), Some(38 | 87 | 1 | 50)) { Ok(out) } else { Err(e) };
        }
        loop {
            let len = d.cStreamName.iter().position(|c| *c == 0).unwrap_or(d.cStreamName.len());
            let name = OsString::from_wide(&d.cStreamName[..len]);
            if name != "::$DATA" {
                out.push(Extra { name, size: d.StreamSize.max(0) as u64 });
            }
            if FindNextStreamW(h, (&raw mut d).cast()) == 0 {
                let e = io::Error::last_os_error();
                FindClose(h);
                return if e.raw_os_error() == Some(38) { Ok(out) } else { Err(e) };
            }
        }
    }
}
/// The path of a stream.
pub fn stream_path(p: &Path, name: &OsStr) -> PathBuf {
    let mut s = p.as_os_str().to_os_string();
    s.push(name);
    PathBuf::from(s)
}

/// Gives the target the owner, the group and the access list of the source. The access list stays when the owner can't.
pub fn copy_rights(from: &Path, to: &Path) -> io::Result<()> {
    let (f, t) = (wide(from.as_os_str()), wide(to.as_os_str()));
    let (mut owner, mut group): (PSID, PSID) = (null_mut(), null_mut());
    let mut dacl: *mut ACL = null_mut();
    let mut sd: PSECURITY_DESCRIPTOR = null_mut();
    let all = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    // SAFETY: the pointers stay in `sd`, which lives until LocalFree.
    unsafe {
        let e = GetNamedSecurityInfoW(f.as_ptr(), SE_FILE_OBJECT, all, &mut owner, &mut group, &mut dacl, null_mut(), &mut sd);
        if e != 0 {
            return Err(io::Error::from_raw_os_error(e as i32));
        }
        let mut e = SetNamedSecurityInfoW(t.as_ptr(), SE_FILE_OBJECT, all, owner, group, dacl, null());
        if e != 0 {
            let dacl_error = SetNamedSecurityInfoW(t.as_ptr(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, null_mut(), null_mut(), dacl, null());
            e = if dacl_error != 0 { dacl_error } else { e };
        }
        LocalFree(sd);
        if e != 0 {
            return Err(io::Error::from_raw_os_error(e as i32));
        }
    }
    Ok(())
}

/// Writes the folder of a new name to the disk. MoveFileExW with write-through does this on Windows.
pub fn sync_folder(_p: &Path) {}

/// The volume of a path that exists.
pub fn volume(p: &Path) -> io::Result<Volume> {
    let real = std::fs::canonicalize(p)?;
    let w = wide(real.as_os_str());
    let mut root = vec![0u16; 1024];
    // the same value as in `Info::id` of the files on it
    let mount = stat(&real)?.id.0;
    let mut v = Volume { folds: true, stable_ids: true, serial: mount, mount, ..Default::default() };
    // SAFETY: all buffers live until the calls end, and their lengths are correct.
    unsafe {
        check(GetVolumePathNameW(w.as_ptr(), root.as_mut_ptr(), root.len() as u32))?;
        let (mut serial, mut flags) = (0u32, 0u32);
        let mut fs = [0u16; 64];
        check(GetVolumeInformationW(root.as_ptr(), null_mut(), 0, &mut serial, null_mut(), &mut flags, fs.as_mut_ptr(), fs.len() as u32))?;
        v.fs = String::from_utf16_lossy(&fs[..fs.iter().position(|c| *c == 0).unwrap_or(0)]);
        v.streams = flags & 0x0004_0000 != 0;
        v.hard_links = flags & 0x0040_0000 != 0;
        v.sparse = flags & 0x40 != 0;
        let (mut spc, mut bps, mut a, mut b) = (0u32, 0u32, 0u32, 0u32);
        if GetDiskFreeSpaceW(root.as_ptr(), &mut spc, &mut bps, &mut a, &mut b) != 0 {
            v.cluster = u64::from(spc) * u64::from(bps);
        }
        let (mut free, mut all) = (0u64, 0u64);
        check(GetDiskFreeSpaceExW(w.as_ptr(), &mut free, null_mut(), &mut all) | i32::from(!real.is_dir()))?;
        if !real.is_dir() {
            GetDiskFreeSpaceExW(root.as_ptr(), &mut free, null_mut(), &mut all);
        }
        v.free = free;
        v.all_free = all;
        let kind = GetDriveTypeW(root.as_ptr());
        v.removable = kind == 2;
        let end = root.iter().position(|c| *c == 0).unwrap_or(0);
        v.disk = String::from_utf16_lossy(&root[..end]).to_lowercase();
        let mut name = [0u16; 64];
        if kind != 4 && GetVolumeNameForVolumeMountPointW(root.as_ptr(), name.as_mut_ptr(), name.len() as u32) != 0 {
            let len = name.iter().position(|c| *c == 0).unwrap_or(0).saturating_sub(1);
            let volume = PathBuf::from(OsString::from_wide(&name[..len]));
            if let Ok(f) = raw(&volume, 0, ALL, OPEN_EXISTING, 0) {
                let mut n = [0u32; 3];
                let mut got = 0u32;
                if DeviceIoControl(f.as_raw_handle() as HANDLE, IOCTL_STORAGE_GET_DEVICE_NUMBER, null(), 0, n.as_mut_ptr().cast(), 12, &mut got, null_mut()) != 0 {
                    v.disk = format!("disk{}", n[1]);
                }
            }
        }
    }
    v.rules();
    Ok(v)
}

/// NTFS shares its free space with no other volume.
pub fn store(_: &Path) -> Option<String> {
    None
}
/// A mount in a folder is a junction here, and `stat` shows it.
pub fn mount_points() -> Vec<PathBuf> {
    Vec::new()
}

/// The last name of `p`, which exists, is its real name. A short name of 8.3 form names another file, which has a long name.
pub fn named(p: &Path) -> bool {
    let (Some(want), w) = (p.file_name(), wide(p.as_os_str())) else { return true };
    // SAFETY: `d` lives until the call ends, and both texts end with 0.
    unsafe {
        let mut d: WIN32_FIND_DATAW = std::mem::zeroed();
        let h = FindFirstFileW(w.as_ptr(), &mut d);
        if h == INVALID_HANDLE_VALUE {
            return true;
        }
        FindClose(h);
        let want = wide(want);
        CompareStringOrdinal(want.as_ptr(), -1, d.cFileName.as_ptr(), -1, 1) == CSTR_EQUAL
    }
}

/// The extra data `name` of `a` is at `b` too, with the same bytes.
pub fn same_extra(a: &Path, b: &Path, name: &OsStr) -> bool {
    matches!((std::fs::read(stream_path(a, name)), std::fs::read(stream_path(b, name))), (Ok(x), Ok(y)) if x == y)
}

/// The lock of a job folder: a file that no other process can open.
pub fn lock(p: &Path) -> io::Result<File> {
    OpenOptions::new().read(true).write(true).create(true).truncate(false).share_mode(0).custom_flags(0).access_mode(GENERIC_READ | GENERIC_WRITE).open(p)
}

/// A lock file that others can read. The holder writes its name into it.
pub fn lock_shown(p: &Path) -> io::Result<File> {
    raw(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT)
}
/// The end of a lock: here the close of the file is sufficient, because no program gets a copy of it.
pub fn unlock(_: &File) {}
/// The name of this PC.
pub fn machine() -> String {
    std::env::var("COMPUTERNAME").unwrap_or_default()
}
/// The bytes of the file are not on this PC, and a read would load them: offline, recall on open, recall on data access.
pub fn away(i: &Info) -> bool {
    i.attrs & (0x1000 | 0x4_0000 | 0x40_0000) != 0
}
/// Others can't write this file by accident.
pub fn protect(p: &Path) -> io::Result<()> {
    set_attrs(p, READONLY)
}

/// The local date (year, month, day) of a time in seconds from 1970.
pub fn local_date(secs: i64) -> Option<(u32, u32, u32)> {
    let v = u64::try_from(secs.checked_mul(10_000_000)?.checked_add(EPOCH)?).ok()?;
    let f = FILETIME { dwLowDateTime: v as u32, dwHighDateTime: (v >> 32) as u32 };
    // SAFETY: the structures live until the calls end.
    unsafe {
        let mut utc: SYSTEMTIME = std::mem::zeroed();
        let mut local: SYSTEMTIME = std::mem::zeroed();
        if FileTimeToSystemTime(&f, &mut utc) == 0 || SystemTimeToTzSpecificLocalTime(null(), &utc, &mut local) == 0 {
            return None;
        }
        Some((u32::from(local.wYear), u32::from(local.wMonth), u32::from(local.wDay)))
    }
}

const COMPRESSED: u32 = 0x800;
// The names of the system, not numbers: the number after GET is DELETE, which changes the file.
use windows_sys::Win32::System::Ioctl::{FSCTL_GET_EXTERNAL_BACKING, FSCTL_SET_COMPRESSION};
const TAG_DEDUP: u32 = 0x8000_0013;

#[link(name = "ntdll")]
extern "system" {
    fn RtlSetThreadPlaceholderCompatibilityMode(mode: i8) -> i8;
}
/// While this value lives, the thread sees which files are placeholders of a cloud program. Windows hides it from most programs.
pub struct Placeholders(i8);
impl Placeholders {
    pub fn seen() -> Placeholders {
        // SAFETY: the call takes a number. 2 is PHCM_EXPOSE_PLACEHOLDERS.
        Placeholders(unsafe { RtlSetThreadPlaceholderCompatibilityMode(2) })
    }
}
impl Drop for Placeholders {
    fn drop(&mut self) {
        if self.0 >= 0 {
            // SAFETY: as above.
            unsafe { RtlSetThreadPlaceholderCompatibilityMode(self.0) };
        }
    }
}

/// Why new bytes for this file go to another place of the disk than the old ones. None: they replace the old ones. It opens no data, so
/// a cloud program does not bring the file back.
pub fn moves(p: &Path, i: &Info) -> io::Result<Option<&'static str>> {
    if i.attrs & REPARSE != 0 {
        let tag = read_link(p).ok().and_then(|d| d.get(1..5).map(|t| u32::from_le_bytes([t[0], t[1], t[2], t[3]])));
        return Ok(Some(if tag == Some(TAG_DEDUP) { "deduplicated" } else { "placeholder" }));
    }
    // offline, recall on open, recall on data access
    if i.attrs & (0x1000 | 0x4_0000 | 0x40_0000) != 0 {
        return Ok(Some("placeholder"));
    }
    for (bit, why) in [(ENCRYPTED, "encrypted"), (COMPRESSED, "compressed"), (SPARSE, "sparse")] {
        if i.attrs & bit != 0 {
            return Ok(Some(why));
        }
    }
    // the compression of system files (compact.exe /exe) has no attribute
    let f = raw(p, FILE_READ_ATTRIBUTES, ALL, OPEN_EXISTING, NOFOLLOW)?;
    let (mut b, mut got) = ([0u8; 64], 0u32);
    // SAFETY: the buffer lives until the call ends.
    let backed = unsafe { DeviceIoControl(f.as_raw_handle() as HANDLE, FSCTL_GET_EXTERNAL_BACKING, null(), 0, b.as_mut_ptr().cast(), b.len() as u32, &mut got, null_mut()) } != 0;
    Ok(backed.then_some("compressed"))
}
/// The file system writes new data to a new place.
pub fn always_moves(fs: &str) -> bool {
    fs.eq_ignore_ascii_case("ReFS")
}

/// New files in this folder get no compression.
pub fn no_compression(folder: &Path) -> io::Result<()> {
    if stat(folder)?.attrs & COMPRESSED == 0 {
        return Ok(());
    }
    let f = raw(folder, GENERIC_READ | GENERIC_WRITE, ALL, OPEN_EXISTING, NOFOLLOW)?;
    let (none, mut got) = (0u16, 0u32);
    // SAFETY: the buffer lives until the call ends.
    check(unsafe { DeviceIoControl(f.as_raw_handle() as HANDLE, FSCTL_SET_COMPRESSION, (&raw const none).cast(), 2, null_mut(), 0, &mut got, null_mut()) })
}

/// A share of the network. `real`: the path from `canonicalize`.
pub fn remote(real: &Path, _: &Volume) -> bool {
    real.to_string_lossy().starts_with("\\\\?\\UNC\\")
}

/// The places that the system needs: (path, true when also each item inside is protected).
pub fn protected() -> Vec<(PathBuf, bool)> {
    let mut list = Vec::new();
    for (name, inside) in [
        ("SystemRoot", true), ("ProgramFiles", true), ("ProgramFiles(x86)", true), ("ProgramW6432", true), ("ProgramData", false),
        ("USERPROFILE", false), ("PUBLIC", false), ("ALLUSERSPROFILE", false), ("APPDATA", false), ("LOCALAPPDATA", false),
    ] {
        if let Some(p) = std::env::var_os(name).filter(|v| !v.is_empty()).map(PathBuf::from) {
            list.push((p, inside));
        }
    }
    let users = std::env::var_os("USERPROFILE").map(PathBuf::from).and_then(|p| p.parent().map(Path::to_path_buf));
    // the folder of all users, and each folder in it
    list.extend(users.iter().map(|u| (u.clone(), false)));
    list.extend(users.iter().flat_map(std::fs::read_dir).flatten().flatten().map(|e| (e.path(), false)));
    list
}
/// The place of the running system.
pub fn system_roots() -> Vec<PathBuf> {
    vec![PathBuf::from(format!("{}\\", std::env::var("SystemDrive").unwrap_or_else(|_| "C:".into())))]
}
/// A file that starts the system, in the root of a drive.
pub fn starts_system(p: &Path, i: &Info) -> bool {
    i.attrs & 4 != 0 && p.parent().is_some_and(|u| u.parent().is_none())
}
/// The bytes from the end of a file to the end of its last cluster. The end of the file moves there, so the write reaches them.
pub fn slack(size: u64, cluster: u64) -> u64 {
    // a very small file is inside of the MFT, and a larger size would move it out
    if size < 4096 || cluster == 0 { 0 } else { size.next_multiple_of(cluster) - size }
}
