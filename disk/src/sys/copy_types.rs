//! The types that the copy engine shares with the two systems.
use std::io;


/// What a path names. A link is never followed to find this.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    File,
    Folder,
    Link,
    /// A device, a pipe or a socket. The copy never opens one.
    Other,
}

#[derive(Debug, Clone, Copy)]
pub struct Info {
    pub kind: Kind,
    pub size: u64,
    /// Nanoseconds from 1970. `born` is 0 when the system does not tell it.
    pub mtime: i64,
    pub atime: i64,
    pub born: i64,
    /// Windows: the file attributes. Linux: the mode.
    pub attrs: u32,
    /// The volume and the file in it.
    pub id: (u64, u64),
    pub links: u64,
    pub sparse: bool,
    pub uid: u32,
    pub gid: u32,
}

/// A volume that holds a path.
#[derive(Debug, Clone, Default)]
pub struct Volume {
    /// Tells this file system from another one, also after the drive came back.
    pub serial: u64,
    /// The volume part of `Info::id` for the files on it.
    pub mount: u64,
    pub fs: String,
    pub cluster: u64,
    pub free: u64,
    /// The free space with the part that this user can't fill: a quota, or the reserve of the file system.
    pub all_free: u64,
    /// The key of the physical disk, for the queue.
    pub disk: String,
    pub removable: bool,
    /// The names are the same with another case.
    pub folds: bool,
    /// The largest file, or `u64::MAX`.
    pub most: u64,
    /// The step of a file time in nanoseconds.
    pub step: i64,
    /// FAT, exFAT or NTFS rules apply to the names.
    pub plain_names: bool,
    pub streams: bool,
    pub hard_links: bool,
    pub sparse: bool,
    /// The number of a file stays the same after the drive came back.
    pub stable_ids: bool,
}

impl Volume {
    /// Sets the limits that follow from the name of the file system.
    pub fn rules(&mut self) {
        let fs = self.fs.to_ascii_lowercase();
        let fat32 = matches!(fs.as_str(), "fat32" | "fat" | "vfat" | "msdos" | "fat16");
        let exfat = fs == "exfat";
        let ntfs = matches!(fs.as_str(), "ntfs" | "ntfs3" | "fuseblk" | "refs");
        self.most = if fat32 { u32::MAX as u64 } else { u64::MAX };
        self.step = if fat32 { 2_000_000_000 } else if exfat { 10_000_000 } else if ntfs || cfg!(windows) { 100 } else { 1 };
        if fat32 || exfat {
            self.folds = true;
            self.plain_names = true;
        }
        if ntfs && cfg!(unix) {
            self.folds = true;
            self.plain_names = true;
        }
    }
}

/// An alternate data stream (Windows) or an extended attribute (Linux).
pub struct Extra {
    pub name: std::ffi::OsString,
    pub size: u64,
}

/// The ID names one file. Some network shares and file systems give 0 or all ones for each file: such an ID tells nothing.
pub fn known_id(id: (u64, u64)) -> bool {
    id.1 != 0 && id.1 != u64::MAX
}

/// The store of free space that the volume of a path shares with other volumes: a btrfs or bcachefs file system, or a ZFS pool. `mountinfo`: the
/// text of /proc/self/mountinfo. None: the volume shares its space with no other one.
pub fn store_of(mountinfo: &str, path: &str) -> Option<String> {
    let plain = |s: &str| s.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
    let lines = mountinfo.lines().filter_map(|l| l.split_once(" - ")).filter_map(|(left, right)| Some((plain(left.split(' ').nth(4)?), right)));
    // a later mount at the same place is on top
    let on = lines.filter(|l| std::path::Path::new(path).starts_with(&l.0)).max_by_key(|l| l.0.len())?.1;
    let mut r = on.split(' ');
    match (r.next()?, plain(r.next()?)) {
        (fs @ ("btrfs" | "bcachefs"), source) => Some(format!("{fs} {source}")),
        ("zfs", source) => Some(format!("zfs {}", source.split('/').next().unwrap_or_default())),
        _ => None,
    }
}

/// The two IDs name one file.
pub fn same_id(a: (u64, u64), b: (u64, u64)) -> bool {
    known_id(a) && a == b
}

pub fn other(text: &str) -> io::Error {
    io::Error::other(text.to_string())
}

/// The parts of an absolute path: the prefix and the names. `.` goes away, and `..` makes the path invalid.
pub fn split_names(rest: &str, sep: char) -> Option<Vec<&str>> {
    let names: Vec<&str> = rest.split(sep).filter(|n| !n.is_empty() && *n != ".").collect();
    (!names.iter().any(|n| *n == ".." || n.contains('\0'))).then_some(names)
}

