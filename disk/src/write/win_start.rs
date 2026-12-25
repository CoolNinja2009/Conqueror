//! The operation `win_start`: makes the start files of Windows again with bcdboot, after a copy of the old ones. Windows only.
//!
//! The plan only reads: the Windows folder, the disk, its table and the volume of the partition. The apply gives the partition a drive
//! letter when it has none, and takes it away at the end, also after a failure.
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::Command;

use serde_json::{json, Map, Value};

use super::dev::Sys;
use super::pc_start::{self, Checks, Host, Volume, WinHost};
use super::plan;
use super::request::{number, text, Request};
use super::run::Control;
use crate::job::Fail;
use crate::table::{self, Style};

const MIB: u64 = 1 << 20;
/// The most that the copy of the old files takes.
const MOST_BYTES: u64 = 512 * MIB;
const MOST_FILES: usize = 4000;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Firmware {
    Uefi,
    Bios,
    All,
}
impl Firmware {
    fn word(self) -> &'static str {
        match self {
            Firmware::Uefi => "UEFI",
            Firmware::Bios => "BIOS",
            Firmware::All => "ALL",
        }
    }
    fn uefi(self) -> bool {
        self != Firmware::Bios
    }
    fn bios(self) -> bool {
        self != Firmware::Uefi
    }
}

#[derive(Debug, Clone)]
pub struct Wanted {
    windows: String,
    firmware: Firmware,
    start: u64,
    /// The folder for the copy of the old files.
    undo: String,
}

pub(super) fn parse(o: &Map<String, Value>) -> Result<Wanted, Fail> {
    let want = |k: &str| o.get(k).ok_or_else(|| Fail::protocol(format!("{k} is missing.")));
    let windows = text(want("windows")?, "windows")?;
    let windows = windows.trim_end_matches(['\\', '/']).to_string();
    // a folder on a drive with a letter: nothing that begins with two backslashes, and nothing that bcdboot could read as a switch
    let drive = windows.as_bytes();
    let on_drive = drive.len() > 3 && drive[0].is_ascii_alphabetic() && drive[1] == b':' && drive[2] == b'\\';
    let unix = cfg!(not(windows)) && windows.starts_with('/');
    if !(on_drive || unix) || windows.contains(['"', '*', '?', '<', '>', '|']) || windows.split('\\').any(|p| p == "..") {
        return Err(Fail::protocol("`windows` is not a folder such as D:\\Windows."));
    }
    let firmware = match want("firmware")?.as_str() {
        Some("UEFI") => Firmware::Uefi,
        Some("BIOS") => Firmware::Bios,
        Some("ALL") => Firmware::All,
        _ => return Err(Fail::protocol("`firmware` is not UEFI, BIOS or ALL.")),
    };
    number(want("number")?, "number")?;
    Ok(Wanted { windows, firmware, start: number(want("start")?, "start")?, undo: pc_start::full_path(want("undo")?, "undo")? })
}

/// The machine of a program file (PE).
fn machine_of(path: &Path) -> Option<u16> {
    let mut b = Vec::new();
    fs::File::open(path).ok()?.take(4096).read_to_end(&mut b).ok()?;
    let at = u32::from_le_bytes(b.get(0x3C..0x40)?.try_into().ok()?) as usize;
    if b.get(..2)? != b"MZ" || b.get(at..at.checked_add(4)?)? != b"PE\0\0" {
        return None;
    }
    Some(u16::from_le_bytes(b.get(at + 4..at + 6)?.try_into().ok()?))
}

struct Ready<'a> {
    win: &'a dyn WinHost,
    checks: Checks,
    volume: Volume,
    hash: String,
}

/// The reads and the checks. The plan and the apply call this.
fn prepare<'a>(sys: &dyn Sys, host: &'a dyn Host, request: &Request, w: &Wanted) -> Result<Ready<'a>, Fail> {
    let win = host.windows().ok_or_else(|| Fail::unsupported("Only Windows makes the start files of Windows."))?;
    let disk = request.targets.first().ok_or_else(|| Fail::protocol("The request has no target."))?;
    let (facts, dev) = plan::prove(sys, disk)?;
    let mut checks = Checks::default();
    if facts.twin {
        checks.fail("twin", "Two disks have the same identity.", "Disconnect one of them.");
    }
    if facts.read_only {
        checks.fail("disk", "The disk is read-only.", "");
    }
    if facts.system {
        checks.warn("system", "This is the disk of the running Windows. The PC then starts with the new files.");
    }

    // the Windows folder
    let system32 = Path::new(&w.windows).join("System32");
    let machine = machine_of(&system32.join("winload.efi"));
    if machine.is_none() {
        checks.fail("windows", format!("{} has no Windows that Conqueror can read: System32\\winload.efi is missing.", w.windows), "Select the Windows folder of an installed Windows.");
    }
    if w.firmware.bios() && !system32.join("winload.exe").is_file() {
        checks.fail("windows", "This Windows can't start a PC in BIOS mode: System32\\winload.exe is missing.", "Use UEFI.");
    }
    if let Some(m) = machine.filter(|m| w.firmware.uefi() && *m != win.machine()) {
        checks.fail("arch", format!("This Windows is for another processor ({m:#06x}) than this PC ({:#06x}).", win.machine()), "Make its start files on a PC with that processor.");
    }

    // the partition
    let t = table::read(&*dev);
    let part = t.partitions(&*dev).into_iter().find(|p| p.start == w.start);
    let Some(part) = part else {
        return Err(Fail::new("identity", "The partition isn't at its place anymore."));
    };
    let volume = win.volume(&disk.path, w.start)?.unwrap_or_default();
    let fs_name = volume.fs.to_ascii_uppercase();
    if volume.root.is_empty() || fs_name.is_empty() {
        checks.fail("volume", "Windows can't read the file system of this partition.", "Format it with FAT32 first.");
    } else if w.firmware.uefi() && fs_name != "FAT32" {
        checks.fail("format", format!("A PC with UEFI starts from FAT32, and this partition has {fs_name}."), "Select the EFI system partition.");
    } else if fs_name != "FAT32" && fs_name != "NTFS" {
        checks.fail("format", format!("A PC with BIOS starts from NTFS or FAT32, and this partition has {fs_name}."), "");
    }
    if w.firmware.bios() {
        let active = t.style == Style::Mbr && t.mbr.as_ref().is_some_and(|m| m.entries.iter().any(|e| e.used() && e.boot == 0x80 && u64::from(e.first_lba) * u64::from(dev.sector()) == w.start));
        if !active {
            checks.fail("active", "A PC with BIOS starts from the active partition of an MBR disk, and this partition is not it.", "Make it active first.");
        }
    } else if t.style == Style::Gpt && part.type_guid.is_some_and(|g| table::guid_text(&g) != "c12a7328-f81f-11d2-ba4b-00a0c93ec93b") {
        checks.warn("esp", "This is not an EFI system partition. Some firmware starts only from one.");
    }
    // the files of a first time need more space than new ones in the place of old ones
    let first = !volume.root.is_empty() && !Path::new(&volume.root).join(if w.firmware.uefi() { "EFI\\Microsoft\\Boot" } else { "Boot" }).is_dir();
    let need = if first { 40 * MIB } else { 8 * MIB };
    if !volume.root.is_empty() && !fs_name.is_empty() && volume.free < need {
        checks.fail("space", format!("The partition has {} MiB free, and the start files need {} MiB.", volume.free / MIB, need / MIB), "Remove files that you don't need from it.");
    }
    if Path::new(&w.undo).exists() {
        checks.fail("copy", "The folder for the copy of the old files is there already.", "Give a new folder.");
    }

    let hash = pc_start::hash(&json!([
        "win_start", w.windows, w.firmware.word(), w.undo, plan::identity(disk), part.start, part.length, fs_name, machine, win.machine()
    ]));
    Ok(Ready { win, checks, volume, hash })
}

pub(super) fn plan_json(sys: &dyn Sys, host: &dyn Host, request: &Request, w: &Wanted) -> Result<Value, Fail> {
    let r = prepare(sys, host, request, w)?;
    let steps = ["copy_old", "start_files"].iter().enumerate().map(|(i, kind)| json!({"n": i + 1, "kind": kind, "partition": 0, "to": w.start, "length": 0})).collect();
    Ok(pc_start::plan_value("win_start", r.hash, &r.checks, steps, json!({})))
}

struct Copier {
    bytes: u64,
    files: usize,
}
impl Copier {
    /// Copies a file or a folder. A link is left out.
    fn copy(&mut self, from: &Path, to: &Path, locked: &mut Vec<PathBuf>) -> Result<(), Fail> {
        let meta = match fs::symlink_metadata(from) {
            Ok(m) => m,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(()),
            Err(e) => return Err(e.into()),
        };
        self.files += 1;
        if self.files > MOST_FILES {
            return Err(Fail::new("check", "The old start files are too many to copy."));
        }
        if meta.is_dir() {
            fs::create_dir_all(to)?;
            for entry in fs::read_dir(from)? {
                let entry = entry?;
                self.copy(&entry.path(), &to.join(entry.file_name()), locked)?;
            }
        } else if meta.is_file() {
            self.bytes = self.bytes.saturating_add(meta.len());
            if self.bytes > MOST_BYTES {
                return Err(Fail::new("check", "The old start files are too large to copy."));
            }
            if let Some(parent) = to.parent() {
                fs::create_dir_all(parent)?;
            }
            if let Err(e) = fs::copy(from, to) {
                // ERROR_SHARING_VIOLATION and ERROR_LOCK_VIOLATION: the store that Windows has open now
                if !matches!(e.raw_os_error(), Some(32 | 33)) {
                    return Err(e.into());
                }
                locked.push(from.to_path_buf());
            }
        }
        Ok(())
    }
}

pub(super) fn run_tool(program: &Path, args: &[&str]) -> Result<(Option<i32>, String), Fail> {
    let mut c = Command::new(program);
    c.args(args).stdin(std::process::Stdio::null());
    #[cfg(windows)]
    std::os::windows::process::CommandExt::creation_flags(&mut c, 0x0800_0000); // CREATE_NO_WINDOW
    let out = c.output().map_err(|e| Fail::new("engine", format!("{} didn't start: {e}", program.display())))?;
    let mut said = String::from_utf8_lossy(&out.stdout).into_owned();
    said.push_str(&String::from_utf8_lossy(&out.stderr));
    let said: String = said.trim().chars().take(400).collect();
    Ok((out.status.code(), said))
}

/// The old BCD store and the old start files, in the folder of the request.
fn keep_old(win: &dyn WinHost, w: &Wanted, root: &Path) -> Result<(), Fail> {
    let to = Path::new(&w.undo);
    fs::create_dir(to).map_err(|e| Fail::new("io", format!("The folder for the copy of the old files can't be made. Nothing changed: {e}")))?;
    let mut all: Vec<&[&str]> = Vec::new();
    if w.firmware.uefi() {
        all.push(&["EFI", "Microsoft", "Boot"]);
        // bcdboot also writes EFI\Boot\bootx64.efi, and that can be the start file of another system
        all.push(&["EFI", "Boot"]);
    }
    if w.firmware.bios() {
        all.push(&["Boot"]);
        all.push(&["bootmgr"]);
    }
    let mut copier = Copier { bytes: 0, files: 0 };
    let mut locked = Vec::new();
    for parts in all {
        let (mut from, mut into) = (root.to_path_buf(), to.to_path_buf());
        for p in parts {
            from.push(p);
            into.push(p);
        }
        copier.copy(&from, &into, &mut locked)?;
    }
    // Windows has the BCD store of the running system open: bcdedit saves a copy of it. Its log files need no copy.
    let store = locked.iter().any(|f| f.file_name().is_some_and(|n| n.eq_ignore_ascii_case("BCD")));
    if let Some(other) = locked.iter().find(|f| !f.file_name().is_some_and(|n| n.to_string_lossy().to_ascii_uppercase().starts_with("BCD"))) {
        return Err(Fail::new("locked", format!("{} is in use, so it can't be copied. Nothing changed.", other.display())));
    }
    if store {
        let into = to.join("BCD");
        let into = into.to_str().ok_or_else(|| Fail::protocol("The path of the copy is not UTF-8."))?;
        let (code, said) = run_tool(&win.bcdedit(), &["/export", into])?;
        if code != Some(0) || !Path::new(into).is_file() {
            return Err(Fail::new("io", format!("The old BCD store can't be saved. Nothing changed. {said}")));
        }
    }
    Ok(())
}

pub(super) fn apply(sys: &dyn Sys, host: &dyn Host, request: &Request, w: &Wanted, control: &Control) -> Result<Value, Fail> {
    let r = prepare(sys, host, request, w)?;
    if r.hash != request.plan {
        return Err(Fail::new("changed", "The PC changed after the plan. Nothing changed."));
    }
    r.checks.refuse()?;
    control.go()?;
    keep_old(r.win, w, Path::new(&r.volume.root))?;
    control.go()?;
    // the guard takes a temporary letter away when this function ends, also with an error
    let mounted = match &r.volume.letter {
        Some(_) => None,
        None => Some(r.win.mount(&r.volume)?),
    };
    let letter = mounted.as_ref().map(|m| m.letter().to_string()).or_else(|| r.volume.letter.clone()).unwrap_or_default();
    let (code, said) = run_tool(&r.win.bcdboot(), &[&w.windows, "/s", &letter, "/f", w.firmware.word()])?;
    drop(mounted);
    if code != Some(0) {
        let code = code.map_or_else(|| "none".to_string(), |c| c.to_string());
        return Err(Fail::new("engine", format!("bcdboot ended with the code {code}: {said} The old files are in {}.", w.undo)));
    }
    Ok(json!({"firmware": w.firmware.word(), "copy": w.undo, "output": said}))
}
