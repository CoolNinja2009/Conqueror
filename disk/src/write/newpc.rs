//! The operation `newpc`: prepares a Windows that does not run for other hardware (docs/notes/disks-write-protocol.md). A restored
//! Windows starts only the disk drivers that its old PC used. This operation opens its SYSTEM hive and makes the standard disk drivers
//! start, and it can add drivers from a folder with DISM.
//!
//! The request has no path to the Windows folder: it names a partition of a disk, and the folder is `Windows` on it. The disk of the
//! running system is refused. A link or a junction on the way to a file is refused: it can point into the running system.
use std::fs;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};

use super::dev::Sys;
use super::newpc_logs::{self, LOGS};
use super::pc_start::{self, Checks, Host};
use super::plan;
use super::request::{text, Request};
use super::run::Control;
use super::win_start;
use crate::hive::{self, Hive};
use crate::job::Fail;

/// A SYSTEM hive is some tens of MiB.
const MOST_HIVE: u64 = 512 << 20;
/// The most items that the search for `.inf` files visits.
const MOST_ITEMS: usize = 20_000;
/// The drivers of Windows for the usual disk controllers. They must start at the start of the system (0).
const STANDARD: [&str; 3] = ["stornvme", "storahci", "pciide"];
/// The drivers of Intel RAID that a maker of a PC adds. Windows stops at the start when one of them must load and its file is missing.
const ADDED: [&str; 2] = ["iaStorVD", "iaStorAVC"];
const OFF: u32 = 4;

#[derive(Debug, Clone)]
pub struct Wanted {
    start: u64,
    /// The folder with drivers for DISM.
    drivers: Option<String>,
    /// The new file for the copy of the old hive.
    undo: String,
    /// True: the files of `undo` go back to the Windows.
    restore: bool,
}

pub(super) fn parse(o: &Map<String, Value>) -> Result<Wanted, Fail> {
    let want = |k: &str| o.get(k).ok_or_else(|| Fail::protocol(format!("{k} is missing.")));
    let number = |k: &str| want(k)?.as_u64().ok_or_else(|| Fail::protocol(format!("{k} is not a number.")));
    number("number")?;
    let drivers = match o.get("drivers") {
        None => None,
        Some(v) => {
            let p = pc_start::full_path(v, "drivers")?;
            // nothing that DISM could read as a part of a switch
            if p.contains(['"', '*', '?', '<', '>', '|']) || p.starts_with("\\\\") {
                return Err(Fail::protocol("`drivers` is not a folder."));
            }
            Some(text(v, "drivers")?)
        }
    };
    // the job folder of the helper: nothing uses it now
    o.get("work").map(|v| pc_start::full_path(v, "work")).transpose()?;
    let restore = o.get("restore").is_some_and(|v| v.as_bool() == Some(true));
    Ok(Wanted { start: number("start")?, drivers, undo: pc_start::full_path(want("undo")?, "undo")?, restore })
}

/// A file or folder below `root`, with no difference for the case of letters. None: it is not there. A link is refused.
fn find(root: &Path, names: &[&str]) -> Result<Option<PathBuf>, Fail> {
    let mut at = root.to_path_buf();
    for name in names {
        let entries = match fs::read_dir(&at) {
            Ok(e) => e,
            Err(e) if matches!(e.kind(), std::io::ErrorKind::NotFound | std::io::ErrorKind::NotADirectory) => return Ok(None),
            Err(e) => return Err(e.into()),
        };
        let mut next = None;
        for entry in entries {
            let entry = entry?;
            if entry.file_name().to_str().is_some_and(|n| n.eq_ignore_ascii_case(name)) {
                if entry.file_type()?.is_symlink() {
                    return Err(Fail::new("check", format!("{} is a link, and Conqueror doesn't follow it.", entry.path().display())));
                }
                next = Some(entry.path());
                break;
            }
        }
        match next {
            Some(n) => at = n,
            None => return Ok(None),
        }
    }
    Ok(Some(at))
}

/// True: the file of the driver of this service is missing in the Windows folder. An unknown form of its path counts as present.
fn missing(h: &Hive, key: hive::Key, windows: &Path, service: &str) -> Result<bool, Fail> {
    let path = h.text(key, "ImagePath").map_err(damaged)?.unwrap_or_default();
    let path = if path.is_empty() { format!("System32\\drivers\\{service}.sys") } else { path };
    let lower = path.to_ascii_lowercase();
    let cut = ["\\systemroot\\", "%systemroot%\\"].iter().find(|p| lower.starts_with(**p)).map_or(0, |p| p.len());
    let rest = &path[cut..];
    if cut == 0 && !lower.starts_with("system32\\") || rest.split('\\').any(|p| p.is_empty() || p == "." || p == "..") || rest.contains(['/', ':']) {
        return Ok(false);
    }
    Ok(find(windows, &rest.split('\\').collect::<Vec<_>>())?.is_none())
}

fn damaged(e: hive::Error) -> Fail {
    Fail::new("format", e.to_string())
}

/// Changes the hive in memory. The result: one line for each change. `windows`: the Windows folder, for the files of the drivers.
pub fn change(h: &mut Hive, windows: &Path) -> Result<Vec<String>, Fail> {
    let select = h.open_key("Select").map_err(damaged)?.ok_or_else(|| Fail::new("format", "The registry file has no list of control sets."))?;
    let mut sets = Vec::new();
    for name in ["Current", "Default", "LastKnownGood"] {
        if let Some(n) = h.dword(select, name).map_err(damaged)?.filter(|n| (1..1000).contains(n)) {
            if !sets.contains(&n) {
                sets.push(n);
            }
        }
    }
    let mut done = Vec::new();
    let mut found = false;
    for set in sets {
        let name = format!("ControlSet{set:03}");
        let Some(services) = h.open_key(&format!("{name}\\Services")).map_err(damaged)? else { continue };
        for service in STANDARD {
            let Some(key) = h.child(services, service).map_err(damaged)? else { continue };
            // a driver without its file must not get the order to start
            let Some(start) = h.dword(key, "Start").map_err(damaged)? else { continue };
            if missing(h, key, windows, service)? {
                continue;
            }
            found = true;
            if start != 0 {
                h.set_dword(key, "Start", 0).map_err(damaged)?;
                done.push(format!("{name}: {service} starts with Windows (it was {start})."));
            }
            if let Some(over) = h.child(key, "StartOverride").map_err(damaged)? {
                if h.delete_values(over).map_err(damaged)? > 0 {
                    done.push(format!("{name}: {service} loses the value that stops it on other hardware."));
                }
            }
        }
        for service in ADDED {
            let Some(key) = h.child(services, service).map_err(damaged)? else { continue };
            if h.dword(key, "Start").map_err(damaged)? == Some(0) && missing(h, key, windows, service)? {
                h.set_dword(key, "Start", OFF).map_err(damaged)?;
                done.push(format!("{name}: {service} is off, because its file is missing."));
            }
        }
    }
    if !found {
        return Err(Fail::new("check", "This Windows has none of the standard disk drivers, so Conqueror can't prepare it."));
    }
    Ok(done)
}

/// The `.inf` files of a folder with its subfolders, with their lengths, in a fixed order.
fn drivers_of(folder: &Path) -> Result<Vec<(String, u64)>, Fail> {
    let (mut todo, mut all, mut seen) = (vec![folder.to_path_buf()], Vec::new(), 0);
    while let Some(dir) = todo.pop() {
        let entries = match fs::read_dir(&dir) {
            Ok(e) => e,
            // the root of an NTFS drive has "System Volume Information", which only the system can read
            Err(e) if e.kind() == std::io::ErrorKind::PermissionDenied && dir != folder => continue,
            Err(e) => return Err(e.into()),
        };
        for entry in entries {
            let entry = entry?;
            seen += 1;
            if seen > MOST_ITEMS {
                return Err(Fail::new("check", "The folder with drivers has too many files. Select a smaller folder."));
            }
            let kind = entry.file_type()?;
            if kind.is_dir() {
                todo.push(entry.path());
            } else if kind.is_file() && entry.path().extension().is_some_and(|e| e.eq_ignore_ascii_case("inf")) {
                all.push((entry.path().display().to_string(), entry.metadata()?.len()));
            }
        }
    }
    all.sort();
    Ok(all)
}

struct Ready {
    checks: Checks,
    /// The hive file, its old bytes and its new bytes.
    file: PathBuf,
    old: Vec<u8>,
    new: Vec<u8>,
    /// SYSTEM.LOG1 and SYSTEM.LOG2: their places and their old bytes.
    logs: [Option<PathBuf>; 2],
    old_logs: [Option<Vec<u8>>; 2],
    changes: Vec<String>,
    hash: String,
}

/// The reads and the checks. The plan and the apply call this.
fn prepare(sys: &dyn Sys, host: &dyn Host, request: &Request, w: &Wanted) -> Result<Ready, Fail> {
    let disk = request.targets.first().ok_or_else(|| Fail::protocol("The request has no target."))?;
    let (facts, dev) = plan::prove(sys, disk)?;
    let mut checks = Checks::default();
    if facts.system {
        checks.fail("system", "This disk has the system that runs now.", "Start this PC from another system, or connect the disk to another PC.");
    }
    if facts.twin {
        checks.fail("twin", "Two disks have the same identity.", "Disconnect one of them.");
    }
    if facts.read_only {
        checks.fail("disk", "The disk is read-only.", "");
    }
    if !crate::table::read(&*dev).partitions(&*dev).iter().any(|p| p.start == w.start) {
        return Err(Fail::new("identity", "The partition isn't at its place anymore."));
    }
    let mut ready = Ready { checks, file: PathBuf::new(), old: Vec::new(), new: Vec::new(), logs: [None, None], old_logs: [None, None], changes: Vec::new(), hash: String::new() };
    // no file of the running system is read or changed
    if !facts.system {
        examine(host, &disk.path, w, &mut ready)?;
    }
    let inf = match &w.drivers {
        None => Vec::new(),
        Some(_) if host.windows().is_none() => {
            ready.checks.fail("drivers", "Only Windows can add drivers from a folder.", "Leave the folder out, or do this in Windows.");
            Vec::new()
        }
        Some(folder) => {
            let inf = if Path::new(folder).is_dir() { drivers_of(Path::new(folder))? } else { Vec::new() };
            if inf.is_empty() {
                ready.checks.fail("drivers", "The folder has no drivers: no file of the type .inf.", "Select the folder with the unpacked drivers.");
            }
            inf
        }
    };
    if !w.restore && copies(&w.undo).iter().any(|p| Path::new(p).exists()) {
        ready.checks.fail("copy", "The file for the copy of the old registry is there already.", "Give a new name.");
    }
    if ready.checks.can_apply() && ready.changes.is_empty() && inf.is_empty() && !w.restore {
        ready.checks.fail("nothing", "This Windows already starts its standard disk drivers. Nothing to change.", "Select a folder to add more drivers.");
    }
    // a take back is for the files that the plan read
    let copy = if w.restore { copies(&w.undo).iter().map(|p| fs::read(p).ok().map(|b| Sha256::digest(b).iter().map(|b| format!("{b:02x}")).collect::<String>())).collect::<Vec<_>>() } else { Vec::new() };
    let mut all = Sha256::new();
    all.update(&ready.old);
    for log in &ready.old_logs {
        all.update(log.as_ref().map_or(u64::MAX, |l| l.len() as u64).to_le_bytes());
        all.update(log.as_deref().unwrap_or_default());
    }
    let sum = all.finalize().iter().map(|b| format!("{b:02x}")).collect::<String>();
    ready.hash = pc_start::hash(&json!(["newpc", plan::identity(disk), w.start, w.drivers, w.undo, w.restore, sum, copy, ready.changes, inf]));
    Ok(ready)
}

/// The Windows of the partition: its hive, and what changes in it.
fn examine(host: &dyn Host, disk: &str, w: &Wanted, r: &mut Ready) -> Result<(), Fail> {
    let Some(root) = host.root(disk, w.start)? else {
        r.checks.fail("volume", "The system can't open the files of this partition.", "Unlock it, or mount it first.");
        return Ok(());
    };
    let root = PathBuf::from(root);
    let windows = find(&root, &["Windows"])?;
    let file = find(&root, &["Windows", "System32", "config", "SYSTEM"])?;
    let (Some(windows), Some(file)) = (windows, file) else {
        r.checks.fail("windows", "This partition has no Windows.", "Select the partition of an installed Windows.");
        return Ok(());
    };
    // a Windows that sleeps has its registry in memory, and it writes that back
    if let Some(h) = find(&root, &["hiberfil.sys"])? {
        let mut mark = [0u8; 4];
        match fs::File::open(h)?.read_exact(&mut mark) {
            Ok(()) if mark.eq_ignore_ascii_case(b"hibr") => r.checks.fail("asleep", "This Windows is in hibernation.", "Start it once and shut it down fully."),
            // an empty file has no Windows that sleeps, but a file that can't be read can have one
            Err(e) if e.kind() != std::io::ErrorKind::UnexpectedEof => return Err(e.into()),
            _ => {}
        }
    }
    let old = read(&file)?;
    for (i, name) in LOGS.iter().enumerate() {
        r.logs[i] = find(&root, &["Windows", "System32", "config", name])?;
        r.old_logs[i] = r.logs[i].as_deref().map(read).transpose()?;
    }
    (r.file, r.old) = (file, old);
    if w.restore {
        if !Path::new(&w.undo).is_file() {
            r.checks.fail("copy", "The copy of the old registry isn't there.", "");
        } else if saved(w).is_err() {
            r.checks.fail("copy", "The copy of the old registry is damaged.", "");
        } else {
            r.changes = vec!["The registry files from before go back.".to_string()];
        }
        return Ok(());
    }
    match Hive::open(r.old.clone()) {
        Ok(mut h) => {
            r.changes = change(&mut h, &windows)?;
            r.new = h.finish();
            if !r.changes.is_empty() {
                let above = r.old_logs.iter().flatten().filter_map(|l| newpc_logs::last_entry(l)).max().unwrap_or(0);
                newpc_logs::pass(&mut r.new, above);
            }
        }
        Err(e @ hive::Error::Dirty) => r.checks.fail("dirty", e.to_string(), "Start this Windows once and shut it down fully."),
        Err(e) => r.checks.fail("hive", e.to_string(), "Restore this Windows again."),
    }
    Ok(())
}

pub(super) fn plan_json(sys: &dyn Sys, host: &dyn Host, request: &Request, w: &Wanted) -> Result<Value, Fail> {
    let r = prepare(sys, host, request, w)?;
    let mut kinds = if w.restore { Vec::new() } else { vec!["copy_old"] };
    if !r.changes.is_empty() {
        kinds.push("start_drivers");
    }
    if w.drivers.is_some() && !w.restore {
        kinds.push("add_drivers");
    }
    let steps = kinds.iter().enumerate().map(|(i, kind)| json!({"n": i + 1, "kind": kind, "partition": 0, "to": w.start, "length": 0})).collect();
    Ok(pc_start::plan_value("newpc", r.hash, &r.checks, steps, json!({"changes": r.changes})))
}

/// Writes a file that is not there, to the end, and reads it back.
fn new_file(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    let mut f = fs::OpenOptions::new().write(true).create_new(true).open(path)?;
    f.write_all(bytes)?;
    f.sync_all()?;
    drop(f);
    proved(path, bytes)
}

fn proved(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    if fs::read(path)? == bytes { Ok(()) } else { Err(std::io::Error::other("the file has other bytes than the program wrote")) }
}

fn read(path: &Path) -> Result<Vec<u8>, Fail> {
    let mut all = Vec::new();
    fs::File::open(path)?.take(MOST_HIVE + 1).read_to_end(&mut all)?;
    if all.len() as u64 > MOST_HIVE {
        return Err(Fail::new("format", "A registry file is too large."));
    }
    Ok(all)
}

/// The names of the copy: the hive, and its two logs.
fn copies(undo: &str) -> [String; 3] {
    [undo.to_string(), format!("{undo}.LOG1"), format!("{undo}.LOG2")]
}

fn next_of(file: &Path) -> PathBuf {
    file.with_file_name("SYSTEM.cqnew")
}

/// Removes the rest of an earlier run.
fn clear_next(file: &Path) -> std::io::Result<()> {
    match fs::remove_file(next_of(file)) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e),
        _ => Ok(()),
    }
}

/// The new file is complete before it takes the place of the old one.
fn replace(file: &Path, bytes: &[u8]) -> std::io::Result<()> {
    let next = next_of(file);
    let put = new_file(&next, bytes).and_then(|()| fs::rename(&next, file));
    if put.is_err() {
        let _ = fs::remove_file(&next);
    }
    put
}

/// Gives a log other bytes. The file stays, so that it keeps its rights. It is hidden, so it can't be made anew.
fn rewrite(file: &Path, bytes: &[u8]) -> std::io::Result<()> {
    let mut f = fs::OpenOptions::new().write(true).create(true).truncate(false).open(file)?;
    f.set_len(0)?;
    f.write_all(bytes)?;
    f.sync_all()?;
    drop(f);
    proved(file, bytes)
}

/// The saved hive. The program saved a clean one, so each other content is damage.
fn saved(w: &Wanted) -> Result<Vec<u8>, Fail> {
    let old = read(Path::new(&w.undo))?;
    Hive::open(old.clone()).map_err(damaged)?;
    Ok(old)
}

/// Puts the saved files back. The logs go first: the changed hive ignores them, and the old hive needs them.
fn take_back(r: &Ready, w: &Wanted) -> Result<(), Fail> {
    let [_, one, two] = copies(&w.undo);
    let old = saved(w)?;
    clear_next(&r.file)?;
    for (i, copy) in [one, two].iter().enumerate() {
        let bytes = if Path::new(copy).is_file() { read(Path::new(copy))? } else { Vec::new() };
        let to = r.logs[i].clone().unwrap_or_else(|| r.file.with_file_name(LOGS[i]));
        if r.logs[i].is_some() || !bytes.is_empty() {
            rewrite(&to, &bytes).map_err(|e| Fail::new("io", format!("A log of the registry can't be written. Do it again: {e}")))?;
        }
    }
    replace(&r.file, &old).map_err(|e| Fail::new("io", format!("The registry file can't be written. Do it again: {e}")))
}

pub(super) fn apply(sys: &dyn Sys, host: &dyn Host, request: &Request, w: &Wanted, control: &Control) -> Result<Value, Fail> {
    let r = prepare(sys, host, request, w)?;
    if r.hash != request.plan {
        return Err(Fail::new("changed", "The disk changed after the plan. Nothing changed."));
    }
    r.checks.refuse()?;
    control.go()?;
    if w.restore {
        take_back(&r, w)?;
        return Ok(json!({"changes": r.changes, "copy": w.undo, "drivers": false, "output": ""}));
    }
    let [hive, one, two] = copies(&w.undo);
    // before the copy is there: `undo` can have the name of this file, and the copy must stay
    clear_next(&r.file)?;
    for (path, bytes) in [(hive, Some(&r.old)), (one, r.old_logs[0].as_ref()), (two, r.old_logs[1].as_ref())] {
        if let Some(bytes) = bytes {
            new_file(Path::new(&path), bytes).map_err(|e| Fail::new("io", format!("The copy of the old registry can't be saved. Nothing changed: {e}")))?;
        }
    }
    control.go()?;
    if !r.changes.is_empty() {
        replace(&r.file, &r.new).map_err(|e| Fail::new("io", format!("The registry file can't be written. Nothing changed: {e}")))?;
        // the old logs: the new hive ignores them already, and they go after it is in its place
        for log in r.logs.iter().flatten() {
            rewrite(log, &[]).map_err(|e| Fail::new("io", format!("The registry file changed, and an old log can't be emptied: {e}")))?;
        }
    }
    let mut said = String::new();
    if let Some(folder) = &w.drivers {
        let done = add_drivers(host, request, w, folder);
        said = done.map_err(|e| {
            let kept = if r.changes.is_empty() { "" } else { " The standard disk drivers are ready." };
            Fail::new("engine", format!("The drivers from the folder weren't added.{kept} {} The old registry is in {}.", e.text, w.undo))
        })?;
    }
    Ok(json!({"changes": r.changes, "copy": w.undo, "drivers": w.drivers.is_some(), "output": said}))
}

/// `dism /Add-Driver` for the Windows of the partition. DISM needs a drive letter.
fn add_drivers(host: &dyn Host, request: &Request, w: &Wanted, folder: &str) -> Result<String, Fail> {
    let win = host.windows().ok_or_else(|| Fail::unsupported("Only Windows can add drivers from a folder."))?;
    let disk = request.targets.first().ok_or_else(|| Fail::protocol("The request has no target."))?;
    let volume = win.volume(&disk.path, w.start)?.ok_or_else(|| Fail::new("identity", "The partition isn't at its place anymore."))?;
    let mounted = match &volume.letter {
        Some(_) => None,
        None => Some(win.mount(&volume)?),
    };
    let letter = mounted.as_ref().map(|m| m.letter().to_string()).or_else(|| volume.letter.clone()).unwrap_or_default();
    let image = format!("/Image:{letter}\\");
    let driver = format!("/Driver:{}", folder.trim_end_matches(['\\', '/']));
    // "D:" alone is the current folder of the drive
    let driver = if driver.ends_with(':') { format!("{driver}\\") } else { driver };
    let (code, said) = win_start::run_tool(&win.dism(), &[&image, "/Add-Driver", &driver, "/Recurse"])?;
    drop(mounted);
    if code != Some(0) {
        let code = code.map_or_else(|| "none".to_string(), |c| c.to_string());
        return Err(Fail::new("engine", format!("DISM ended with the code {code}: {said}")));
    }
    Ok(said)
}
