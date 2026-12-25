//! `check`: a check of a file system that changes nothing. It starts the tool of the system in its read-only mode: `chkdsk` without a
//! switch on Windows, and the `fsck` tools with their "no change" switch on Linux.
use serde_json::{json, Value};
use std::io::Read;
use std::process::{Child, Command, Stdio};
use std::sync::mpsc;
use std::time::Duration;

use crate::job::{Fail, Job};

/// Splits the output of a tool into lines. A tool writes its progress with CR and no LF: only the last state of a line stays.
#[derive(Default)]
pub struct Lines {
    rest: String,
}
impl Lines {
    fn clean(line: &str) -> Option<String> {
        let last = line.rsplit('\r').map(str::trim_end).find(|s| !s.trim().is_empty())?;
        Some(last.chars().filter(|c| !c.is_control() || *c == '\t').take(400).collect())
    }
    /// The complete lines in `text` and the part from before.
    pub fn push(&mut self, text: &str) -> Vec<String> {
        self.rest.push_str(text);
        let mut out = Vec::new();
        while let Some(at) = self.rest.find('\n') {
            out.extend(Lines::clean(&self.rest[..at]));
            self.rest.drain(..=at);
        }
        // progress without an end can be long: keep only its last state
        if self.rest.len() > 4096 {
            if let Some(cr) = self.rest.trim_end_matches('\r').rfind('\r') {
                self.rest.drain(..=cr);
            } else {
                out.extend(Lines::clean(&std::mem::take(&mut self.rest)));
            }
        }
        out
    }
    pub fn end(&mut self) -> Option<String> {
        Lines::clean(&std::mem::take(&mut self.rest))
    }
}

/// The child ends when this value goes, so a stop or an error leaves no process. It only reads, so this is safe.
struct Running(Child);
impl Drop for Running {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// Runs the tool and sends its lines as rows. The exit code, or None when a signal ended the tool.
fn run_tool(job: &Job, mut command: Command, decode: fn(&[u8]) -> String) -> Result<Option<i32>, Fail> {
    let (reader, writer) = std::io::pipe()?;
    command.stdin(Stdio::null()).stdout(writer.try_clone()?).stderr(writer);
    let mut child = Running(command.spawn().map_err(|e| Fail::new("io", format!("The check could not start: {e}")))?);
    drop(command); // it holds the other ends of the pipe
    let (tx, rx) = mpsc::channel::<Vec<u8>>();
    std::thread::spawn(move || {
        let mut reader = reader;
        let mut b = [0u8; 4096];
        while let Ok(n @ 1..) = reader.read(&mut b) {
            if tx.send(b[..n].to_vec()).is_err() {
                break;
            }
        }
    });
    let mut lines = Lines::default();
    let mut rows = 0u32;
    let mut row = |text: String| {
        rows += 1;
        if rows <= 2000 {
            job.row(json!({"text": text}));
        }
    };
    loop {
        job.alive()?;
        match rx.recv_timeout(Duration::from_millis(100)) {
            Ok(bytes) => lines.push(&decode(&bytes)).into_iter().for_each(&mut row),
            Err(mpsc::RecvTimeoutError::Timeout) => {}
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        }
    }
    lines.end().into_iter().for_each(&mut row);
    loop {
        job.alive()?;
        if let Some(status) = child.0.try_wait()? {
            return Ok(status.code());
        }
        std::thread::sleep(Duration::from_millis(50));
    }
}

/// The result for the exit code of chkdsk without a switch: 0 no errors, 2 a cleanup is necessary, 3 errors that it did not repair
/// or a check that it could not do. `known`: the system can read the file system, so code 3 means errors.
pub fn chkdsk_result(code: Option<i32>, known: bool) -> &'static str {
    match code {
        Some(0) => "ok",
        Some(2) => "errors",
        Some(3) if known => "errors",
        _ => "unknown",
    }
}

/// The result for the exit code of a Linux tool in its "no change" mode.
pub fn fsck_result(fs: &str, code: Option<i32>) -> &'static str {
    match (fs, code) {
        (_, Some(0)) => "ok",
        ("ext2" | "ext3" | "ext4" | "exfat", Some(4)) => "errors",
        ("vfat" | "exfat" | "ntfs" | "xfs" | "btrfs", Some(1)) => "errors",
        _ => "unknown",
    }
}

#[cfg(windows)]
mod win {
    use std::os::windows::process::CommandExt;
    use std::process::Command;
    use std::ptr::null_mut;

    use windows_sys::Win32::Globalization::{GetOEMCP, MultiByteToWideChar};
    use windows_sys::Win32::Storage::FileSystem::{
        FindFirstVolumeW, FindNextVolumeW, FindVolumeClose, GetVolumeInformationW, GetVolumePathNamesForVolumeNameW,
    };
    use windows_sys::Win32::System::SystemInformation::GetSystemDirectoryW;
    use windows_sys::Win32::System::Threading::CREATE_NO_WINDOW;

    use crate::job::{Fail, Job, PartRef};
    use crate::sys;

    const IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: u32 = 0x0056_0000;

    fn until_zero(b: &[u16]) -> String {
        String::from_utf16_lossy(b.split(|c| *c == 0).next().unwrap_or(&[]))
    }

    /// The names of all volumes: "\\?\Volume{...}\".
    pub(crate) fn volumes() -> Vec<String> {
        let mut list = Vec::new();
        let mut b = [0u16; 64];
        // SAFETY: the length of the buffer goes with it, and the search is closed.
        unsafe {
            let find = FindFirstVolumeW(b.as_mut_ptr(), b.len() as u32);
            if find == windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE {
                return list;
            }
            loop {
                list.push(until_zero(&b));
                if FindNextVolumeW(find, b.as_mut_ptr(), b.len() as u32) == 0 {
                    break;
                }
            }
            FindVolumeClose(find);
        }
        list
    }

    /// The disk number and the start of each part of a volume.
    pub(crate) fn extents(volume: &str) -> Vec<(u32, u64)> {
        let Ok(h) = sys::open(volume.trim_end_matches('\\'), 0, 0) else { return Vec::new() };
        let mut b = vec![0u8; 8 + 32 * 24];
        if sys::ioctl(&h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, &[], &mut b).is_err() {
            return Vec::new();
        }
        let n = u32::from_le_bytes([b[0], b[1], b[2], b[3]]).min(32) as usize;
        (0..n)
            .map(|i| {
                let e = &b[8 + i * 24..8 + i * 24 + 24];
                (u32::from_le_bytes(e[..4].try_into().unwrap_or_default()), u64::from_le_bytes(e[8..16].try_into().unwrap_or_default()))
            })
            .collect()
    }

    /// What chkdsk gets: the drive letter, or the name of the volume.
    fn argument(volume: &str) -> String {
        let name: Vec<u16> = volume.encode_utf16().chain([0]).collect();
        let mut paths = [0u16; 1024];
        let mut n = 0;
        // SAFETY: the name ends with 0, and the length of the buffer goes with it.
        let ok = unsafe { GetVolumePathNamesForVolumeNameW(name.as_ptr(), paths.as_mut_ptr(), paths.len() as u32, &mut n) };
        let first = until_zero(&paths);
        if ok != 0 && first.len() == 3 && first.ends_with(":\\") {
            first[..2].into()
        } else {
            volume.trim_end_matches('\\').into()
        }
    }

    fn readable(volume: &str) -> bool {
        let name: Vec<u16> = volume.encode_utf16().chain([0]).collect();
        let mut fs = [0u16; 32];
        // SAFETY: the name ends with 0, and the length of the buffer goes with it.
        unsafe {
            GetVolumeInformationW(name.as_ptr(), null_mut(), 0, null_mut(), null_mut(), null_mut(), fs.as_mut_ptr(), fs.len() as u32) != 0
        }
    }

    /// chkdsk writes in the code page of the console, or in UTF-16.
    pub(super) fn decode(b: &[u8]) -> String {
        if b.len() >= 2 && b.iter().skip(1).step_by(2).filter(|c| **c == 0).count() * 2 > b.len() / 2 {
            let w: Vec<u16> = b.as_chunks::<2>().0.iter().map(|c| u16::from_le_bytes(*c)).filter(|c| *c != 0xFEFF).collect();
            return String::from_utf16_lossy(&w);
        }
        let mut w = vec![0u16; b.len()];
        // SAFETY: both lengths go with their buffers. A character never needs more units than it has bytes.
        let n = unsafe { MultiByteToWideChar(GetOEMCP(), 0, b.as_ptr(), b.len() as i32, w.as_mut_ptr(), w.len() as i32) };
        String::from_utf16_lossy(&w[..n.max(0) as usize])
    }

    pub(super) fn check(job: &Job, part: PartRef) -> Result<(&'static str, Option<i32>), Fail> {
        let d = job.disk()?;
        // the open disk keeps its number until the check ends
        let _disk = sys::open_facts(d)?;
        let volume = volumes()
            .into_iter()
            .find(|v| extents(v).iter().any(|e| i64::from(e.0) == d.number && e.1 == part.start))
            .ok_or_else(|| Fail::unsupported("Windows can't read a file system on this partition."))?;
        let mut system = [0u16; 260];
        // SAFETY: the length of the buffer goes with it.
        let n = unsafe { GetSystemDirectoryW(system.as_mut_ptr(), system.len() as u32) };
        if n == 0 || n as usize >= system.len() {
            return Err(Fail::new("io", "The system folder is not known."));
        }
        let mut c = Command::new(format!("{}\\chkdsk.exe", until_zero(&system)));
        // no switch: chkdsk reads and reports, and changes nothing
        c.arg(argument(&volume)).creation_flags(CREATE_NO_WINDOW);
        let code = super::run_tool(job, c, decode)?;
        Ok((super::chkdsk_result(code, readable(&volume)), code))
    }
}

#[cfg(target_os = "linux")]
mod linux {
    use std::fs;
    use std::path::Path;
    use std::process::Command;

    use serde_json::json;

    use crate::job::{Fail, Job, PartRef};
    use crate::sys::{self, sys_text};

    fn decode(b: &[u8]) -> String {
        String::from_utf8_lossy(b).into_owned()
    }

    /// The program, the switches that change nothing, and the package that has it.
    fn tool(kind: &str) -> Option<(&'static str, &'static [&'static str], &'static str)> {
        Some(match kind {
            "ext2" | "ext3" | "ext4" => ("e2fsck", &["-f", "-n"], "e2fsprogs"),
            "ntfs" => ("ntfsfix", &["--no-action"], "ntfs-3g"),
            "vfat" => ("fsck.fat", &["-n"], "dosfstools"),
            "exfat" => ("fsck.exfat", &["-n"], "exfatprogs"),
            "xfs" => ("xfs_repair", &["-n"], "xfsprogs"),
            "btrfs" => ("btrfs", &["check", "--readonly"], "btrfs-progs"),
            _ => return None,
        })
    }

    pub(super) fn check(job: &Job, part: PartRef) -> Result<(&'static str, Option<i32>), Fail> {
        let d = job.disk()?;
        let disk = sys::open_commands(d)?;
        let dir = sys::sys_dir(&disk)?;
        let found = fs::read_dir(&dir)?.filter_map(Result::ok).map(|e| e.path()).find(|p| {
            p.join("partition").exists() && sys_text(p, "start").and_then(|s| s.parse::<u64>().ok()) == Some(part.start / 512)
        });
        let dir = found.ok_or_else(|| Fail::new("identity", "The partition is not on the disk."))?;
        let number = sys_text(&dir, "dev").ok_or_else(|| Fail::new("io", "The partition has no device number."))?;
        let name = dir.file_name().and_then(|n| n.to_str()).ok_or_else(|| Fail::new("io", "The partition has no name."))?;
        let kind = fs::read_to_string(format!("/run/udev/data/b{number}"))
            .ok()
            .and_then(|t| t.lines().find_map(|l| l.strip_prefix("E:ID_FS_TYPE=").map(str::to_string)))
            .ok_or_else(|| Fail::unsupported("The system doesn't know the file system on this partition."))?;
        let (program, switches, package) = tool(&kind).ok_or_else(|| Fail::unsupported(format!("There is no check for {kind}.")))?;
        let program = ["/usr/sbin", "/sbin", "/usr/bin", "/bin"]
            .iter()
            .map(|f| Path::new(f).join(program))
            .find(|p| p.is_file())
            .ok_or_else(|| Fail::unsupported(format!("The check needs the package {package}.")))?;
        let mounted = fs::read_to_string("/proc/self/mountinfo")
            .is_ok_and(|t| t.lines().any(|l| l.split_whitespace().nth(2) == Some(number.as_str())));
        if mounted {
            job.row(json!({"text": "The partition is in use, so the result of this check isn't reliable. Unmount it and check again."}));
        }
        let mut c = Command::new(program);
        c.args(switches).arg(format!("/dev/{name}")).env("LC_ALL", "C");
        let code = super::run_tool(job, c, decode)?;
        // a mounted file system changes during the check, so an error can be false
        let result = super::fsck_result(&kind, code);
        Ok((if mounted && result == "errors" { "unknown" } else { result }, code))
    }
}

#[cfg(target_os = "linux")]
use linux::check;
#[cfg(windows)]
use win::check;
#[cfg(windows)]
pub(crate) use win::{extents, volumes};

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    let part = job.part()?;
    if job.disk()?.image.is_some() {
        return Err(Fail::unsupported("A disk image has no check."));
    }
    let (result, code) = check(job, part)?;
    Ok(json!({"result": result, "exit_code": code}))
}
