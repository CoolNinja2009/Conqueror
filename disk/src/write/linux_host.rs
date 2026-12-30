//! `session::Host` on Linux: the list of the disks from /sys, the unmount of a target, the lock of the job and the growth of ext file
//! systems, and the care of a disk. It runs as root, so it takes no path from a request and starts programs only by their full path, without an environment.
//! NOT TESTED AGAINST A DEVICE: only the pure parts have tests.
use std::any::Any;
use std::collections::BTreeSet;
use std::fs;
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use super::dev::Sys;
use super::linux::{btrfs_devices, class_name, disk_name, flags, number, of_the_system, partitions, under, Linux};
use super::care::{self, Care};
use super::session::{Area, Found, Host};
use crate::job::Fail;
use crate::smart::port;
use crate::sys::{serials, sys_text};

/// The environment of the programs that the session starts.
pub const PATH: &str = "/usr/bin:/usr/sbin:/bin:/sbin";
const LOCK: &str = "/run/conqueror-diskwrite.lock";

pub struct LinuxHost;

const BLKROSET: libc::c_ulong = 0x125D;
/// `struct fstrim_range`: start, length, the shortest extent.
const FITRIM: libc::c_ulong = 0xC018_5879;

/// One line of /proc/self/mountinfo.
struct Mounted {
    id: String,
    /// major:minor
    dev: String,
    point: String,
    source: String,
    kind: String,
}
fn mount_info(text: &str) -> Vec<Mounted> {
    let plain = |s: &str| s.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
    text.lines()
        .filter_map(|l| {
            let (head, tail) = l.split_once(" - ")?;
            let mut h = head.split(' ');
            let id = h.next()?.to_string();
            let dev = h.nth(1)?.to_string();
            let point = plain(h.nth(1)?);
            let mut t = tail.split(' ');
            Some(Mounted { id, dev, point, kind: t.next()?.to_string(), source: plain(t.next()?) })
        })
        .collect()
}

/// The device of the file system that has a file, also for btrfs: the device number of its files is in no folder of /sys.
pub(super) fn device_of(file: &str) -> Option<String> {
    let f = fs::OpenOptions::new().read(true).custom_flags(libc::O_PATH | libc::O_CLOEXEC).open(file).ok()?;
    let info = fs::read_to_string(format!("/proc/self/fdinfo/{}", f.as_raw_fd())).ok()?;
    let id = info.lines().find_map(|l| l.strip_prefix("mnt_id:"))?.trim();
    let mounts = mount_info(&fs::read_to_string("/proc/self/mountinfo").ok()?);
    class_name(&mounts.into_iter().find(|m| m.id == id)?.source)
}

/// The mounts of these devices, the last mount first: a mount can be on top of another one.
fn mounts_on(info: Vec<Mounted>, hit: impl Fn(&str, &str) -> bool) -> Vec<Mounted> {
    info.into_iter().rev().filter(|m| hit(&m.dev, &m.source)).collect()
}

/// The serial number that Conqueror gives a loop device: the identity of its file (lx_loop_serial in src/plat/linux/disks.c).
fn loop_serial(dir: &Path) -> Option<String> {
    let m = fs::metadata(sys_text(dir, "loop/backing_file")?).ok()?;
    m.is_file().then(|| format!("{:x}-{:x}", m.dev(), m.ino()))
}

/// The partitions of a disk that the job takes, and the ones that must not be in use. The disk itself is one of them: a file system without
/// a partition table is on it.
fn in_area(name: &str, parts: Vec<(String, u64, u64)>, area: &Area) -> (BTreeSet<String>, BTreeSet<String>) {
    let (mut mine, mut rest) = (BTreeSet::new(), BTreeSet::new());
    let (ranges, whole) = match area {
        Area::Disk => (vec![(0, u64::MAX)], true),
        Area::Part(at, length) => (vec![(*at, *length)], false),
        // no program can have both: Linux refuses the mount of a disk while a partition of it is mounted
        Area::Shared(list) => (list.clone(), true),
    };
    for (part, start, length) in parts {
        let hit = ranges.iter().any(|r| start < r.0.saturating_add(r.1) && r.0 < start.saturating_add(length));
        if hit { mine.insert(part) } else if !matches!(area, Area::Shared(_)) { rest.insert(part) } else { false };
    }
    if whole { mine.insert(name.to_string()) } else { rest.insert(name.to_string()) };
    (mine, rest)
}

/// The mount points that use one of these partitions, also through LUKS, LVM or RAID.
fn users_of(devices: &BTreeSet<String>) -> io::Result<Vec<String>> {
    Ok(mounts_of(devices)?.into_iter().map(|m| m.point).collect())
}
fn mounts_of(devices: &BTreeSet<String>) -> io::Result<Vec<Mounted>> {
    let info = mount_info(&fs::read_to_string("/proc/self/mountinfo")?);
    Ok(mounts_on(info, |dev, source| {
        let real = fs::canonicalize(format!("/sys/dev/block/{dev}")).ok().and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned()));
        let Some(class) = real.or_else(|| class_name(source).filter(|_| source.starts_with('/'))) else { return false };
        let mut all = BTreeSet::new();
        under(&class, &mut all);
        for other in btrfs_devices(&class) {
            under(&other, &mut all);
        }
        all.iter().any(|d| devices.contains(d))
    }))
}

/// The mount points of all that is on a device, the last mount first, and "swap" when the system swaps there.
pub(super) fn points_of(name: &str) -> io::Result<Vec<String>> {
    let me = BTreeSet::from([name.to_string()]);
    let mut list = users_of(&me)?;
    let swaps = fs::read_to_string("/proc/swaps").unwrap_or_default();
    for what in swaps.lines().skip(1).filter_map(|l| l.split_whitespace().next()) {
        let what = what.replace("\\040", " ");
        // a swap file: the device of its file system
        let class = class_name(&what).or_else(|| {
            let m = fs::metadata(&what).ok()?;
            let real = fs::canonicalize(format!("/sys/dev/block/{}:{}", libc::major(m.dev()), libc::minor(m.dev()))).ok()?;
            Some(real.file_name()?.to_string_lossy().into_owned())
        });
        let mut all = BTreeSet::new();
        class.iter().for_each(|c| under(c, &mut all));
        if all.contains(name) {
            list.push("swap".into());
        }
    }
    Ok(list)
}

fn holders(name: &str) -> bool {
    fs::read_dir(format!("/sys/class/block/{name}/holders")).is_ok_and(|mut h| h.next().is_some())
}

/// The percent of the battery when it is under 50 and no charger works. `root`: the folder power_supply of /sys.
fn low_battery(root: &Path) -> Option<u32> {
    let mut least: Option<u32> = None;
    for e in fs::read_dir(root).ok()?.flatten() {
        let dir = e.path();
        match sys_text(&dir, "type").as_deref() {
            // the battery of a mouse has the scope "Device"
            Some("Battery") if sys_text(&dir, "scope").as_deref() != Some("Device") => {
                if matches!(sys_text(&dir, "status").as_deref(), Some("Charging" | "Full" | "Not charging")) {
                    return None;
                }
                least = least.max(sys_text(&dir, "capacity").and_then(|c| c.parse().ok()));
            }
            Some("Mains" | "USB") if sys_text(&dir, "online").as_deref() == Some("1") => return None,
            _ => {}
        }
    }
    least.filter(|p| *p < 50)
}

/// Starts a program of the system by its full path, and waits for its end. The result: its exit code.
fn tool(name: &str, args: &[&str]) -> Result<i32, Fail> {
    let path = PATH.split(':').rev().map(|d| PathBuf::from(d).join(name)).find(|p| p.is_file());
    let path = path.ok_or_else(|| Fail::unsupported(format!("The program {name} isn't installed.")))?;
    let run = Command::new(path).args(args).env_clear().env("PATH", PATH).env("LC_ALL", "C").current_dir("/").stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).status()?;
    Ok(run.code().unwrap_or(-1))
}

/// The folder of a mount, open. Another file system can be on top of it, so the number of the mount must agree.
fn open_mount(m: &Mounted) -> Result<fs::File, Fail> {
    let f = fs::OpenOptions::new().read(true).custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&m.point)?;
    let info = fs::read_to_string(format!("/proc/self/fdinfo/{}", f.as_raw_fd()))?;
    let id = info.lines().find_map(|l| l.strip_prefix("mnt_id:")).map(str::trim);
    if id == Some(m.id.as_str()) { Ok(f) } else { Err(Fail::new("locked", format!("Another file system is in front of {}.", m.point))) }
}

/// TRIM of the free space of a mounted file system.
fn trim(name: &str, start: u64, length: u64, go: &dyn Fn() -> Result<(), Fail>) -> Result<(), Fail> {
    let dir = PathBuf::from(format!("/sys/block/{name}"));
    let parts = partitions(name);
    let part = parts.iter().find(|p| (p.1, p.2) == (start, length)).map(|p| p.0.clone());
    let whole = parts.is_empty() && start == 0 && number(&dir, "size").saturating_mul(512) == length;
    let part = part.or_else(|| whole.then(|| name.to_string())).ok_or_else(|| Fail::new("identity", "The partition changed."))?;
    if number(&dir, "queue/discard_max_bytes") == 0 {
        return Err(Fail::unsupported("The disk has no TRIM."));
    }
    let mounts = mounts_of(&BTreeSet::from([part]))?;
    let last = mounts.first().ok_or_else(|| Fail::unsupported("The partition isn't mounted."))?;
    // a mount of one file, or one behind another mount, doesn't open. Each other mount of the partition is as good
    let (mount, folder) = match mounts.iter().find_map(|m| Some((m, open_mount(m).ok()?))) {
        Some(m) => m,
        None => (last, open_mount(last)?),
    };
    // SAFETY: the call writes the struct, which is only numbers.
    let mut st: libc::statvfs = unsafe { std::mem::zeroed() };
    // SAFETY: the file is open and the struct lives until the end of the call.
    if unsafe { libc::fstatvfs(folder.as_raw_fd(), &mut st) } != 0 {
        return Err(io::Error::last_os_error().into());
    }
    // the addresses of these file systems are not places in it
    let total = if matches!(mount.kind.as_str(), "btrfs" | "bcachefs" | "zfs") { 0 } else { st.f_blocks.saturating_mul(st.f_frsize) };
    for (at, len) in care::trim_parts(total) {
        go()?;
        let mut range = [at, len, 0u64];
        // SAFETY: the call reads and writes three u64.
        if unsafe { libc::ioctl(folder.as_raw_fd(), FITRIM as _, range.as_mut_ptr()) } != 0 {
            let e = io::Error::last_os_error();
            return Err(match e.raw_os_error() {
                Some(libc::EOPNOTSUPP | libc::ENOTTY) => Fail::unsupported("The file system or an encryption below it has no TRIM."),
                _ => Fail::new("io", format!("The TRIM failed: {e}")),
            });
        }
    }
    Ok(())
}

/// The kernel refuses writes to the disk and its partitions, until it restarts or the disk goes away.
fn read_only(name: &str, on: bool) -> Result<(), Fail> {
    let flag = i32::from(on);
    for d in std::iter::once(name.to_string()).chain(partitions(name).into_iter().map(|p| p.0)) {
        let f = flags(&format!("/dev/{d}"), false, libc::O_NONBLOCK | libc::O_NOFOLLOW)?;
        // SAFETY: the call reads one int.
        if unsafe { libc::ioctl(f.as_raw_fd(), BLKROSET as _, &flag) } != 0 {
            return Err(Fail::new("io", format!("Linux didn't change the state of /dev/{d}: {}", io::Error::last_os_error())));
        }
    }
    let dir = PathBuf::from(format!("/sys/block/{name}"));
    // udev and UDisks2 look at the disk again after this. Without it, they only show the new state later
    let _ = fs::write(dir.join("uevent"), "change");
    match sys_text(&dir, "ro").as_deref() == Some(if on { "1" } else { "0" }) {
        true => Ok(()),
        false if on => Err(Fail::new("io", "The disk isn't read-only.")),
        false => Err(Fail::unsupported("The disk itself is write-protected. Move its write switch.")),
    }
}

impl Host for LinuxHost {
    fn pools(&self) -> Option<Arc<dyn super::pools::System>> {
        Some(Arc::new(super::pools::linux::Real::default()))
    }

    fn sys(&self, _: u32) -> Arc<dyn Sys + Send + Sync> {
        Arc::new(Linux)
    }

    fn disks(&self) -> Result<Vec<Found>, Fail> {
        let mut list = Vec::new();
        for e in fs::read_dir("/sys/block")?.flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            if ["zram", "ram", "dm-", "md", "fd", "sr"].iter().any(|s| name.starts_with(s)) {
                continue;
            }
            let Ok(dir) = fs::canonicalize(e.path()) else { continue };
            let size = number(&dir, "size").saturating_mul(512);
            if size > 0 {
                let mut all = serials(&dir);
                all.extend(loop_serial(&dir));
                list.push(Found { path: format!("/dev/{name}"), serials: all, size });
            }
        }
        Ok(list)
    }

    fn stamp(&self, path: &str) -> String {
        let dir = PathBuf::from(format!("/sys/block/{}", disk_name(path).unwrap_or("-")));
        // diskseq is another number for each disk that arrives (Linux 5.15)
        format!("{} {}", sys_text(&dir, "dev").unwrap_or_default(), sys_text(&dir, "diskseq").unwrap_or_default())
    }

    fn hold(&self, path: &str) -> Result<Box<dyn Any + Send>, Fail> {
        disk_name(path)?;
        Ok(Box::new(flags(path, false, libc::O_NONBLOCK | libc::O_NOFOLLOW)?))
    }

    fn stuck(&self, path: &str, area: &Area) -> Result<Vec<String>, Fail> {
        let name = disk_name(path)?;
        let (mine, rest) = in_area(name, partitions(name), area);
        let mut list: Vec<String> = mine.iter().chain(&rest).filter(|d| holders(d)).map(|d| format!("/dev/{d}")).collect();
        for d in rest.iter().filter(|d| !holders(d)) {
            if !users_of(&BTreeSet::from([d.clone()]))?.is_empty() {
                list.push(format!("/dev/{d}"));
            }
        }
        Ok(list)
    }

    fn release(&self, path: &str, area: &Area) -> Result<(), Fail> {
        let name = disk_name(path)?;
        let (mine, _) = in_area(name, partitions(name), area);
        let points = users_of(&mine)?;
        if points.iter().any(|p| of_the_system(p)) {
            return Err(Fail::new("check", "The running system uses the target."));
        }
        let locked = |p: &str| Fail::new("locked", format!("A program uses files in {p}. Close it, then try again. Nothing was written."));
        for p in &points {
            let c = std::ffi::CString::new(p.as_str()).map_err(|_| Fail::protocol("A mount point is not valid."))?;
            // SAFETY: the text lives until the end of the call. Without MNT_FORCE and MNT_DETACH: a volume in use stays.
            if unsafe { libc::umount2(c.as_ptr(), libc::UMOUNT_NOFOLLOW) } != 0 {
                let e = io::Error::last_os_error();
                match e.raw_os_error() {
                    Some(libc::EBUSY) => return Err(locked(p)),
                    Some(libc::EINVAL | libc::ENOENT) => {} // another program unmounted it. The look below decides
                    _ => return Err(Fail::new("locked", format!("{p} can't be unmounted: {e}. Nothing was written."))),
                }
            }
        }
        users_of(&mine)?.first().map_or(Ok(()), |p| Err(locked(p)))
    }

    fn lock(&self) -> Result<Box<dyn Any + Send>, Fail> {
        let f = fs::OpenOptions::new().read(true).write(true).create(true).truncate(false).mode(0o600).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(LOCK)?;
        // SAFETY: the call takes an open file and a number.
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(Fail::new("busy", "Another disk job is in work."));
        }
        Ok(Box::new(f))
    }

    fn battery(&self) -> Option<u32> {
        low_battery(Path::new("/sys/class/power_supply"))
    }

    fn grow(&self, path: &str, start: u64, length: u64) -> Result<(), Fail> {
        let name = disk_name(path)?;
        // the kernel and udev need a moment for the new partitions
        let wait = Instant::now();
        let part = loop {
            let found = partitions(name).into_iter().find(|p| (p.1, p.2) == (start, length)).map(|p| p.0);
            match found.filter(|p| Path::new("/dev").join(p).exists()) {
                Some(p) => break p,
                None if wait.elapsed() > Duration::from_secs(10) => return Err(Fail::new("io", "Linux doesn't show the new partition.")),
                None => std::thread::sleep(Duration::from_millis(100)),
            }
        };
        let device = format!("/dev/{part}");
        // resize2fs wants a check of a file system that is not mounted. It lets a mounted one grow too.
        if users_of(&BTreeSet::from([part]))?.is_empty() {
            let code = tool("e2fsck", &["-f", "-p", &device])?;
            if code & !1 != 0 {
                return Err(Fail::new("engine", format!("e2fsck ended with the code {code}.")));
            }
        }
        match tool("resize2fs", &[&device])? {
            0 => Ok(()),
            code => Err(Fail::new("engine", format!("resize2fs ended with the code {code}."))),
        }
    }

    fn iscsi(&self, ask: &super::iscsi::Ask) -> Result<Value, Fail> {
        super::iscsi::work(&super::linux_net::LinuxNet, ask)
    }

    fn care(&self, path: &str, care: &Care, go: &dyn Fn() -> Result<(), Fail>) -> Result<Value, Fail> {
        let name = disk_name(path)?;
        match care {
            Care::Trim(start, length) => trim(name, *start, *length, go)?,
            Care::ReadOnly(on) => {
                if *on {
                    // a file system that can write must not lose its disk
                    if let Some(d) = self.stuck(path, &Area::Disk)?.first() {
                        return Err(Fail::new("locked", format!("{d} is in use.")));
                    }
                    self.release(path, &Area::Disk)?;
                }
                read_only(name, *on)?;
            }
            Care::Sleep | Care::Power { .. } => {
                // SATA, SAS and USB disks. An NVMe disk and a memory card have no motor and no levels
                if !name.starts_with("sd") {
                    return Err(Fail::unsupported("This kind of disk doesn't have that."));
                }
                let sleep = *care == Care::Sleep;
                if sleep && sys_text(&PathBuf::from(format!("/sys/block/{name}")), "queue/rotational").as_deref() != Some("1") {
                    return Err(Fail::unsupported("The disk has no motor."));
                }
                // the commands need no write access for root. None of them writes a sector
                let port = port(Arc::new(flags(path, false, libc::O_NONBLOCK | libc::O_NOFOLLOW)?));
                if let Care::Power { apm, aam } = care {
                    return care::power(&*port, *apm, *aam);
                }
                // SAFETY: the call has no argument. New files go to the disk now, so it does not start again for them
                unsafe { libc::sync() };
                go()?;
                care::sleep(&*port)?;
            }
        }
        Ok(json!({}))
    }
}

/// The start of a session as root: no environment, no folder of the user, and no end from the terminal.
pub fn guard() {
    let names: Vec<_> = std::env::vars_os().map(|v| v.0).collect();
    for name in names.iter().filter(|n| !n.is_empty()) {
        std::env::remove_var(name);
    }
    std::env::set_var("PATH", PATH);
    let _ = std::env::set_current_dir("/");
    // SAFETY: the calls have no memory. The program has only one thread at this time.
    unsafe {
        libc::umask(0o077);
        libc::signal(libc::SIGHUP, libc::SIG_IGN);
        libc::signal(libc::SIGINT, libc::SIG_IGN);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mounts_of_a_disk() {
        let text = "22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw\n\
                    90 22 8:17 / /run/media/me/My\\040disk rw,nosuid shared:5 - ext4 /dev/sdb1 rw\n\
                    91 90 8:18 /sub /run/media/me/My\\040disk/in rw - vfat /dev/sdb2 rw\n\
                    92 22 0:44 / /mnt/b rw - btrfs /dev/sdb3 rw\n\
                    broken line\n";
        let info = mount_info(text);
        assert_eq!(info.len(), 4);
        assert_eq!((info[3].id.as_str(), info[3].kind.as_str(), info[1].point.as_str()), ("92", "btrfs", "/run/media/me/My disk"));
        let list: Vec<String> = mounts_on(info, |dev, source| dev.starts_with("8:1") || source.starts_with("/dev/sdb")).into_iter().map(|m| m.point).collect();
        assert_eq!(list, ["/mnt/b", "/run/media/me/My disk/in", "/run/media/me/My disk"]);
    }

    #[test]
    fn the_area_of_a_job() {
        let parts = || vec![("sdb1".to_string(), 1 << 20, 1 << 20), ("sdb2".to_string(), 2 << 20, 1 << 20), ("sdb3".to_string(), 3 << 20, 1 << 20)];
        let names = |s: &BTreeSet<String>| s.iter().cloned().collect::<Vec<_>>().join(" ");
        let of = |a: Area| { let (m, r) = in_area("sdb", parts(), &a); (names(&m), names(&r)) };
        assert_eq!(of(Area::Disk), ("sdb sdb1 sdb2 sdb3".into(), "".into()));
        assert_eq!(of(Area::Part(2 << 20, 1 << 20)), ("sdb2".into(), "sdb sdb1 sdb3".into()));
        assert_eq!(of(Area::Shared(vec![(1 << 20, 1 << 20), (3 << 20, 512)])), ("sdb sdb1 sdb3".into(), "".into()));
        assert_eq!(in_area("sdb", Vec::new(), &Area::Shared(vec![(0, 1 << 30)])).0.len(), 1);
    }

    /// The open folder is the one of the mount. No device opens.
    #[test]
    fn the_folder_of_a_mount() {
        let info = mount_info(&fs::read_to_string("/proc/self/mountinfo").unwrap());
        let proc = info.iter().find(|m| m.point == "/proc").expect("/proc");
        assert!(open_mount(proc).is_ok());
        let other = Mounted { id: format!("{}9", proc.id), dev: proc.dev.clone(), point: "/proc".into(), source: String::new(), kind: String::new() };
        assert_eq!(open_mount(&other).unwrap_err().code, "locked");
    }

    /// Only /sys and /proc: no device opens.
    #[test]
    fn the_disks_of_this_pc() {
        let info = mount_info(&fs::read_to_string("/proc/self/mountinfo").unwrap());
        let root = info.iter().find(|m| m.point == "/").and_then(|m| class_name(&m.source));
        let mut all = BTreeSet::new();
        if let Some(r) = &root {
            under(r, &mut all);
        }
        for d in LinuxHost.disks().unwrap() {
            let name = disk_name(&d.path).unwrap();
            assert!(d.size > 0 && !LinuxHost.stamp(&d.path).is_empty());
            if all.contains(name) {
                let points = users_of(&in_area(name, partitions(name), &Area::Disk).0).unwrap();
                assert!(points.iter().any(|p| of_the_system(p)), "{}: {points:?}", d.path);
            }
        }
    }

    #[test]
    fn batteries() {
        let root = std::env::temp_dir().join(format!("cq-power-{}", std::process::id()));
        let put = |name: &str, files: &[(&str, &str)]| {
            let _ = fs::remove_dir_all(root.join(name));
            fs::create_dir_all(root.join(name)).unwrap();
            files.iter().for_each(|f| fs::write(root.join(name).join(f.0), f.1).unwrap());
        };
        put("mouse", &[("type", "Battery\n"), ("scope", "Device\n"), ("capacity", "3\n")]);
        assert_eq!(low_battery(&root), None);
        put("BAT0", &[("type", "Battery\n"), ("status", "Discharging\n"), ("capacity", "31\n")]);
        put("AC", &[("type", "Mains\n"), ("online", "0\n")]);
        assert_eq!(low_battery(&root), Some(31));
        put("AC", &[("type", "Mains\n"), ("online", "1\n")]);
        assert_eq!(low_battery(&root), None);
        put("AC", &[("type", "Mains\n"), ("online", "0\n")]);
        put("BAT0", &[("type", "Battery\n"), ("status", "Discharging\n"), ("capacity", "80\n")]);
        assert_eq!(low_battery(&root), None);
        fs::remove_dir_all(&root).unwrap();
    }
}
