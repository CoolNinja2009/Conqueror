//! Linux: /dev/sdX. NOT TESTED AGAINST A DEVICE: only the pure parts have tests.
use std::any::Any;
use std::collections::BTreeSet;
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::fs::{FileExt, MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use super::dev::{Facts, Mount, Sys, WriteDev};
use super::purge::{Admin, NvmePort, Wire};
use crate::dev::{read_exact_at, Aligned, Dev};
use crate::job::{DiskRef, Fail};
use crate::smart::linux as commands;
use crate::sys::{serials, sys_text};

const BLKGETSIZE64: libc::c_ulong = 0x8008_1272;
const BLKSSZGET: libc::c_ulong = 0x1268;
const BLKRRPART: libc::c_ulong = 0x125F;
const BLKFLSBUF: libc::c_ulong = 0x1261;

pub struct Linux;

/// "/dev/<name>" of a whole disk that /sys/block knows.
pub(super) fn disk_name(path: &str) -> Result<&str, Fail> {
    let name = path.strip_prefix("/dev/").filter(|n| !n.is_empty() && !n.contains(['/', '.', '\0']));
    name.ok_or_else(|| Fail::protocol("The path of the disk is not valid."))
}

/// (device, mount point) of each line of /proc/self/mounts, or (device, "swap") of /proc/swaps.
fn mount_lines(mounts: &str, swaps: &str) -> Vec<(String, String)> {
    let plain = |s: &str| s.replace("\\040", " ").replace("\\011", "\t").replace("\\134", "\\");
    let words = |l: &str| {
        let mut w = l.split_whitespace();
        Some((plain(w.next()?), plain(w.next()?)))
    };
    let mut list: Vec<(String, String)> = mounts.lines().filter_map(words).collect();
    for l in swaps.lines().skip(1) {
        if let Some((what, kind)) = words(l) {
            // a swap file is on the file system that holds it
            let device = if kind == "file" {
                list.iter().filter(|m| Path::new(&what).starts_with(&m.1)).max_by_key(|m| m.1.len()).map(|m| m.0.clone())
            } else {
                Some(what)
            };
            list.extend(device.map(|d| (d, "swap".to_string())));
        }
    }
    list
}

/// The folders of the running system, as lx_system_devs in src/plat/linux/disks.c has them.
pub(super) fn of_the_system(point: &str) -> bool {
    const LIST: [&str; 21] = [
        "/", "/boot", "/boot/efi", "/efi", "/usr", "/home", "/var", "/etc", "/opt", "/root", "/srv", "/nix", "/sysroot", "/gnu", "/run/archiso/bootmnt",
        "/run/live/medium", "/run/initramfs/live", "/cdrom", "/lib/live/mount/medium", "/tmp", "swap",
    ];
    LIST.contains(&point)
}

/// Where the desktop puts the disks of the user.
fn user_place(point: &str) -> bool {
    ["/run/media/", "/media/", "/mnt/"].iter().any(|d| point.starts_with(d)) || matches!(point, "/media" | "/mnt")
}

/// The other devices of a mounted btrfs. The list of the mounts has only one of them.
pub(super) fn btrfs_devices(name: &str) -> Vec<String> {
    let names = |d: PathBuf| -> Vec<String> { fs::read_dir(d).map(|all| all.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect()).unwrap_or_default() };
    let all = names("/sys/fs/btrfs".into()).into_iter().map(|u| names(PathBuf::from(format!("/sys/fs/btrfs/{u}/devices"))));
    all.into_iter().filter(|d| d.iter().any(|n| n == name)).flatten().collect()
}

/// The names in /sys/class/block of a device and of all devices under it (dm-crypt, LVM, RAID).
pub(super) fn under(name: &str, list: &mut BTreeSet<String>) {
    if list.len() > 256 || !list.insert(name.to_string()) {
        return;
    }
    if let Ok(all) = fs::read_dir(format!("/sys/class/block/{name}/slaves")) {
        for e in all.flatten() {
            under(&e.file_name().to_string_lossy(), list);
        }
    }
}

/// The name in /sys/class/block of a device path.
pub(super) fn class_name(device: &str) -> Option<String> {
    let real = fs::canonicalize(device).ok()?;
    real.starts_with("/dev").then(|| real.file_name().map(|n| n.to_string_lossy().into_owned()))?
}

pub(super) fn number(dir: &Path, name: &str) -> u64 {
    sys_text(dir, name).and_then(|t| t.parse().ok()).unwrap_or(0)
}

fn model(dir: &Path) -> String {
    sys_text(dir, "device/model").unwrap_or_default()
}

/// (name, start, length) of each partition of a disk.
pub(super) fn partitions(name: &str) -> Vec<(String, u64, u64)> {
    let dir = PathBuf::from(format!("/sys/block/{name}"));
    let Ok(all) = fs::read_dir(&dir) else { return Vec::new() };
    all.flatten()
        .filter(|e| e.path().join("partition").exists())
        .map(|e| (e.file_name().to_string_lossy().into_owned(), number(&e.path(), "start").saturating_mul(512), number(&e.path(), "size").saturating_mul(512)))
        .collect()
}

fn ioctl_size(f: &File) -> io::Result<u64> {
    let mut size = 0u64;
    // SAFETY: the call writes one u64.
    if unsafe { libc::ioctl(f.as_raw_fd(), BLKGETSIZE64 as _, &mut size) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(size)
}

struct Disk {
    file: File,
    size: u64,
    sector: u32,
    /// The name in /sys/block when other partitions of the disk can stay mounted.
    shared: Option<String>,
    /// The partitions of a shared disk that `lock` holds.
    held: Mutex<Vec<File>>,
}
impl WriteDev for Disk {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if (buf.as_ptr() as usize).is_multiple_of(4096) {
            return read_exact_at(&self.file, offset, buf);
        }
        let mut a = Aligned::new(buf.len());
        read_exact_at(&self.file, offset, &mut a)?;
        buf.copy_from_slice(&a);
        Ok(())
    }
    fn write_at(&self, offset: u64, buf: &[u8]) -> io::Result<()> {
        if (buf.as_ptr() as usize).is_multiple_of(4096) {
            return self.file.write_all_at(buf, offset);
        }
        let mut a = Aligned::new(buf.len());
        a.copy_from_slice(buf);
        self.file.write_all_at(&a, offset)
    }
    fn flush(&self) -> io::Result<()> {
        self.file.sync_all()?;
        // SAFETY: the call has no argument.
        if unsafe { libc::ioctl(self.file.as_raw_fd(), BLKFLSBUF as _) } != 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(())
    }
    fn lock(&self, ranges: &[(u64, u64)]) -> Result<(), Fail> {
        // O_EXCL holds the disk: the open fails when a file system on it is mounted
        let Some(name) = &self.shared else { return Ok(()) };
        let parts = partitions(name);
        if parts.is_empty() {
            // a file system without a partition table is on the disk itself
            let file = flags(&format!("/dev/{name}"), false, libc::O_EXCL | libc::O_NOFOLLOW).map_err(|e| Fail::new("locked", format!("/dev/{name} is in use: {e}")))?;
            self.held.lock().unwrap().push(file);
        }
        for (part, start, length) in parts {
            if !ranges.iter().any(|r| r.0 < start.saturating_add(length) && start < r.0.saturating_add(r.1)) {
                continue;
            }
            let file = patient(5, || flags(&format!("/dev/{part}"), false, libc::O_EXCL | libc::O_NOFOLLOW)).map_err(|e| Fail::new("locked", format!("/dev/{part} is in use: {e}")))?;
            self.held.lock().unwrap().push(file);
        }
        Ok(())
    }
    fn forget(&self) -> Result<(), Fail> {
        self.reread()
    }
    fn reread(&self) -> Result<(), Fail> {
        for f in self.held.lock().unwrap().drain(..) {
            // the partition has its own cache, with the old bytes
            // SAFETY: the call has no argument.
            unsafe { libc::ioctl(f.as_raw_fd(), BLKFLSBUF as _) };
        }
        // udev can have a new partition open for a moment, and then the kernel says EBUSY
        let done = patient(if self.shared.is_some() { 1 } else { 5 }, || {
            // SAFETY: the call has no argument.
            if unsafe { libc::ioctl(self.file.as_raw_fd(), BLKRRPART as _) } != 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
        });
        done.map_err(|e| {
            // places and sizes are the same as before. udev reads the new names and types when the disk closes
            let busy = self.shared.is_some() && e.raw_os_error() == Some(libc::EBUSY);
            Fail::new(if busy { "busy" } else { "io" }, format!("Linux didn't read the table again: {e}"))
        })
    }
}

impl NvmePort for commands::Nvme {
    fn nsid(&self) -> io::Result<u32> {
        self.namespace()
    }
    fn admin(&self, c: &Admin, data: &mut [u8], seconds: u32) -> io::Result<()> {
        self.send(c.opcode, c.nsid, (c.cdw10, c.cdw11), data, seconds)
    }
}

struct Source {
    file: File,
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
        let mut a = Aligned::new(buf.len());
        read_exact_at(&self.file, offset, &mut a)?;
        buf.copy_from_slice(&a);
        Ok(())
    }
}

pub(super) fn flags(path: &str, write: bool, extra: i32) -> io::Result<File> {
    OpenOptions::new().read(true).write(write).custom_flags(extra | libc::O_CLOEXEC).open(path)
}

/// Tries a call again for some seconds while the answer is "busy".
fn patient<T>(seconds: u64, mut call: impl FnMut() -> io::Result<T>) -> io::Result<T> {
    let start = Instant::now();
    loop {
        match call() {
            Err(e) if matches!(e.raw_os_error(), Some(libc::EBUSY | libc::EWOULDBLOCK)) && start.elapsed() < Duration::from_secs(seconds) => std::thread::sleep(Duration::from_millis(100)),
            other => return other,
        }
    }
}

/// udev looks at no disk that has this lock (systemd: "Locking Block Device Access"), so it opens no partition during the job.
fn quiet(file: &File) -> Result<(), Fail> {
    // SAFETY: the call takes an open file and a number.
    patient(5, || if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 { Err(io::Error::last_os_error()) } else { Ok(()) })
        .map_err(|e| Fail::new("locked", format!("Another program works on the target: {e}")))
}

impl Sys for Linux {
    fn facts(&self, path: &str) -> Result<Facts, Fail> {
        let name = disk_name(path)?;
        let dir = fs::canonicalize(format!("/sys/block/{name}")).map_err(|_| Fail::protocol("This is not a whole disk."))?;
        let file = flags(path, false, libc::O_NONBLOCK)?;
        let mut sector = 0i32;
        // SAFETY: the call writes one int.
        if unsafe { libc::ioctl(file.as_raw_fd(), BLKSSZGET as _, &mut sector) } != 0 {
            return Err(io::Error::last_os_error().into());
        }
        let mut facts = Facts { serials: serials(&dir), model: model(&dir), size: ioctl_size(&file)?, sector: sector.max(512) as u32, ..Default::default() };
        facts.read_only = sys_text(&dir, "ro").as_deref() == Some("1");
        // a USB case can say "moving parts" for flash memory
        facts.solid = match sys_text(&dir, "queue/rotational").as_deref() {
            Some("0") => Some(true),
            Some("1") if crate::facts::usb_folder(&dir).is_none() => Some(false),
            _ => None,
        };

        let read = |p: &str| fs::read_to_string(p).unwrap_or_default();
        let lines = mount_lines(&read("/proc/self/mounts"), &read("/proc/swaps"));
        let parts = partitions(name);
        let mine: BTreeSet<&str> = parts.iter().map(|p| p.0.as_str()).chain([name]).collect();
        let mut used = BTreeSet::new();
        let mut system = Vec::new();
        let root = fs::metadata("/")?.dev();
        let root = fs::canonicalize(format!("/sys/dev/block/{}:{}", libc::major(root), libc::minor(root))).ok();
        let root = root.and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned()));
        // the disk of "/" is not known (a system in memory, ZFS): each disk that is mounted in a place of the system counts
        let unknown = root.is_none() && !lines.iter().any(|l| l.1 == "/" && class_name(&l.0).is_some());
        for (device, point) in lines.iter().cloned().chain(root.map(|r| (format!("/dev/{r}"), "/".into()))) {
            let Some(class) = class_name(&device) else { continue };
            let mut all = BTreeSet::new();
            under(&class, &mut all);
            for other in btrfs_devices(&class) {
                under(&other, &mut all);
            }
            for hit in all.iter().filter(|d| mine.contains(d.as_str())) {
                if of_the_system(&point) || unknown && !user_place(&point) {
                    system.push(parts.iter().find(|p| &p.0 == hit).map_or((0, facts.size), |p| (p.1, p.2)));
                }
                used.insert(hit.clone());
            }
        }
        facts.system = !system.is_empty();
        facts.system_parts = Some(system);
        // a partition that another device holds is in use too
        for (part, ..) in &parts {
            if fs::read_dir(format!("/sys/class/block/{part}/holders")).is_ok_and(|mut h| h.next().is_some()) {
                used.insert(part.clone());
            }
        }
        for part in &used {
            let (start, length) = parts.iter().find(|p| &p.0 == part).map_or((0, facts.size), |p| (p.1, p.2));
            facts.mounted.push(Mount { start, length, name: format!("/dev/{part}") });
        }
        if let Some(first) = facts.serials.first() {
            facts.twin = fs::read_dir("/sys/block").is_ok_and(|all| {
                all.flatten().filter(|e| e.file_name().to_string_lossy() != name).any(|e| {
                    let other = fs::canonicalize(e.path()).unwrap_or_default();
                    serials(&other).contains(first) && model(&other) == facts.model && number(&other, "size").saturating_mul(512) == facts.size
                })
            });
        }
        Ok(facts)
    }

    fn open(&self, path: &str, _: u32) -> Result<Arc<dyn Dev>, Fail> {
        let f = self.facts(path)?;
        let serial = f.serials.first().cloned().unwrap_or_default();
        crate::sys::open_disk(&DiskRef { path: path.into(), serial, size: f.size, ..Default::default() })
    }

    fn open_write(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
        disk_name(path)?;
        let file = patient(5, || flags(path, true, libc::O_EXCL | libc::O_DIRECT | libc::O_NOFOLLOW)).map_err(|e| match e.raw_os_error() {
            Some(libc::EBUSY) => Fail::new("locked", "The target is in use. Unmount all of its file systems first."),
            _ => e.into(),
        })?;
        quiet(&file)?;
        let size = ioctl_size(&file)?;
        Ok(Box::new(Disk { file, size, sector, shared: None, held: Mutex::new(Vec::new()) }))
    }

    fn open_shared(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
        let name = disk_name(path)?.to_string();
        let file = flags(path, true, libc::O_DIRECT | libc::O_NOFOLLOW)?;
        quiet(&file)?;
        let size = ioctl_size(&file)?;
        Ok(Box::new(Disk { file, size, sector, shared: Some(name), held: Mutex::new(Vec::new()) }))
    }

    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
        if !path.starts_with("/dev/") || path.contains("..") {
            return Err(Fail::protocol("The path of a volume is not valid."));
        }
        let file = flags(path, false, libc::O_DIRECT)?;
        let size = ioctl_size(&file)?;
        Ok(Arc::new(Source { file, size, sector }))
    }

    fn same(&self, a: &str, b: &str) -> bool {
        match (fs::metadata(a), fs::metadata(b)) {
            (Ok(x), Ok(y)) => x.rdev() == y.rdev() && x.dev() == y.dev() && x.ino() == y.ino(),
            _ => a == b,
        }
    }

    fn holds(&self, file: &str, disk: &str) -> Vec<(u64, u64)> {
        let (Ok(name), Ok(meta)) = (disk_name(disk), fs::metadata(file)) else { return Vec::new() };
        let dir = fs::canonicalize(format!("/sys/dev/block/{}:{}", libc::major(meta.dev()), libc::minor(meta.dev())));
        let device = dir.ok().and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned()));
        let Some(device) = device.or_else(|| super::linux_host::device_of(file)) else { return Vec::new() };
        let mut all = BTreeSet::new();
        under(&device, &mut all);
        for other in btrfs_devices(&device) {
            under(&other, &mut all);
        }
        if all.contains(name) {
            return vec![(0, u64::MAX)];
        }
        partitions(name).into_iter().filter(|p| all.contains(&p.0)).map(|p| (p.1, p.2)).collect()
    }

    fn commands(&self, path: &str) -> Result<Wire, Fail> {
        let name = disk_name(path)?;
        let dir = fs::canonicalize(format!("/sys/block/{name}")).map_err(|_| Fail::protocol("This is not a whole disk."))?;
        if crate::facts::usb_folder(&dir).is_some() {
            return Err(Fail::unsupported("The USB case doesn't pass the erase command safely. Connect the disk directly to the PC."));
        }
        let file = Arc::new(flags(path, false, libc::O_NONBLOCK | libc::O_NOFOLLOW)?);
        if name.starts_with("nvme") {
            Ok(Wire::Nvme(Box::new(commands::Nvme(file))))
        } else if name.starts_with("sd") {
            Ok(Wire::Ata(Box::new(commands::Sg(file))))
        } else {
            Err(Fail::unsupported("This kind of disk has no erase command."))
        }
    }

    fn lock_source(&self, _: &str, mount: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail> {
        Err(Fail::new("locked", format!("{} is mounted.", mount.name)))
    }

    /// The session unmounts it before the first write. A partition that LUKS, LVM or RAID holds stays in use.
    fn free_target(&self, _: &str, mount: &Mount) -> Result<String, Fail> {
        let name = mount.name.strip_prefix("/dev/").unwrap_or_default();
        match fs::read_dir(format!("/sys/class/block/{name}/holders")).is_ok_and(|mut h| h.next().is_none()) {
            true => Ok(format!("Conqueror unmounts {} for the change.", mount.name)),
            false => Err(Fail::new("locked", format!("{} is in use.", mount.name))),
        }
    }

    fn random(&self, buf: &mut [u8]) -> Result<(), Fail> {
        super::system_random(buf)
    }

    fn pc_start(&self) -> Option<&dyn super::pc_start::Host> {
        Some(self)
    }
}

impl super::pc_start::Host for Linux {
    /// The mount point of the partition. The program mounts nothing: the user (or the rescue system) did that.
    fn root(&self, disk: &str, start: u64) -> Result<Option<String>, Fail> {
        let Some(disk) = disk.strip_prefix("/dev/") else { return Ok(None) };
        let Some((part, ..)) = partitions(disk).into_iter().find(|p| p.1 == start) else { return Ok(None) };
        let dev = fs::read_to_string(format!("/sys/class/block/{part}/dev"))?;
        let info = fs::read_to_string("/proc/self/mountinfo")?;
        // another file system can be mounted over the same folder, and the path leads to that one
        let seen = |point: &str| fs::metadata(point).ok().map(|m| std::os::unix::fs::MetadataExt::dev(&m)).map(|d| format!("{}:{}", (d >> 8 & 0xFFF) | (d >> 32 & !0xFFF), (d & 0xFF) | (d >> 12 & !0xFF)));
        Ok(mount_of(&info, dev.trim(), &part, &seen))
    }
    fn vars(&self) -> Result<Box<dyn crate::uefi::Vars>, Fail> {
        crate::uefi_sys::system()
    }
    fn partitions(&self, guid: &[u8; 16]) -> Result<Vec<super::pc_start::Place>, Fail> {
        let mut disks = Vec::new();
        for e in fs::read_dir("/sys/block")?.flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            // no disk of these kinds has a partition that the firmware starts from
            if !["zram", "ram", "loop", "dm-", "md", "fd", "sr"].iter().any(|s| name.starts_with(s)) {
                disks.push(format!("/dev/{name}"));
            }
        }
        Ok(super::pc_start::places(self, &disks, guid))
    }
}

/// The mount point of a whole file system (not of a folder in it) of the device `major:minor` or `/dev/<part>`. `seen`: the device number that
/// the path of a mount point has now.
fn mount_of(info: &str, dev: &str, part: &str, seen: &dyn Fn(&str) -> Option<String>) -> Option<String> {
    let plain = |s: &str| s.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
    let source = format!("/dev/{part}");
    info.lines().find_map(|l| {
        let (head, tail) = l.split_once(" - ")?;
        let mut h = head.split(' ');
        let number = h.nth(2)?;
        let root = h.next()?;
        let point = h.next()?;
        // ntfs-3g shows another device number: its source is the partition
        let mine = number == dev || tail.split(' ').nth(1) == Some(source.as_str());
        (mine && root == "/").then(|| plain(point)).filter(|p| seen(p).as_deref() == Some(number))
    })
}

#[cfg(test)]
mod tests {
    #[test]
    fn the_mount_point_of_a_partition() {
        let info = "36 25 8:3 / /mnt/My\\040Disk rw - ntfs3 /dev/sda3 rw\n37 25 8:3 /sub /mnt/part rw - ntfs3 /dev/sda3 rw\n38 25 0:44 / /mnt/b rw - fuseblk /dev/sdb1 rw\n";
        let seen = |p: &str| Some(if p == "/mnt/b" { "0:44" } else { "8:3" }.to_string());
        assert_eq!(super::mount_of(info, "8:3", "sda3", &seen).as_deref(), Some("/mnt/My Disk"));
        assert_eq!(super::mount_of(info, "8:17", "sdb1", &seen).as_deref(), Some("/mnt/b"));
        assert_eq!(super::mount_of(info, "8:4", "sda4", &seen), None);
        // another disk is mounted over the folder: a write there goes to the wrong Windows
        let other = |_: &str| Some("8:33".to_string());
        assert_eq!(super::mount_of(info, "8:3", "sda3", &other), None);
    }
    use super::*;

    #[test]
    fn only_names_in_dev_are_disks() {
        assert_eq!(disk_name("/dev/sdb").unwrap(), "sdb");
        assert_eq!(disk_name("/dev/nvme0n1").unwrap(), "nvme0n1");
        for bad in ["/dev/", "/dev/disk/by-id/x", "/dev/..", "sdb", "/tmp/a.img"] {
            assert!(disk_name(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn mounts_and_swaps() {
        let mounts = "/dev/sda2 / ext4 rw 0 0\n/dev/sdb1 /mnt/a\\040b ext4 rw 0 0\nproc /proc proc rw 0 0\n";
        let swaps = "Filename Type Size Used Priority\n/dev/sdc1 partition 1 0 -2\n/mnt/a\\040b/swap file 1 0 -3\n";
        let list = mount_lines(mounts, swaps);
        assert!(list.contains(&("/dev/sdb1".into(), "/mnt/a b".into())));
        assert!(list.contains(&("/dev/sdc1".into(), "swap".into())));
        assert!(list.contains(&("/dev/sdb1".into(), "swap".into())));
        assert!(of_the_system("/") && of_the_system("swap") && of_the_system("/home") && !of_the_system("/mnt/a b"));
        assert!(user_place("/mnt/a b") && user_place("/run/media/me/USB") && !user_place("/data") && !user_place("/mnt2"));
    }
}
