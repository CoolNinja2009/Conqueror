//! The operation `rescue_menu`: puts the Conqueror rescue system on the disk of this PC and adds a start entry, or removes all of it.
//! Windows with UEFI only. The design is feature 232 of docs/plans/m24-disk-suite.md.
//!
//! The source is the root folder of a rescue stick. Three signed start programs and `boot\grub\grub.cfg` go to the EFI system
//! partition that started this PC. The kernel and the system go to `ConquerorRescue` on the Windows drive, which only
//! administrators can change: the firmware does not check the signature of these two, so another user must not change them.
//! The new start entry goes to the end of the start order, so the PC starts Windows as before.
use std::fs;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::Command;

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};

use super::dev::Sys;
use super::pc_start::{self, Checks, Host, WinHost};
use super::run::Control;
use super::start_entries::{self, Change, Made};

use crate::job::Fail;
use crate::table::{self, guid_text, Style};
use crate::uefi::{LoadOption, Snapshot, Vars};

const MIB: u64 = 1 << 20;
const FOLDER: &str = "ConquerorRescue";
const ENTRY_NAME: &str = "Conqueror rescue";
const ENTRY_FILE: &str = "\\EFI\\ConquerorRescue\\shimx64.efi";
/// The first line of our grub.cfg. A file without it is not ours.
const MARK: &str = "# Conqueror rescue menu on this PC";
/// The start programs: the name on the stick (in EFI\BOOT) and the name on the EFI system partition.
const EFI: [(&str, &str); 3] = [("BOOTX64.EFI", "shimx64.efi"), ("grubx64.efi", "grubx64.efi"), ("mmx64.efi", "mmx64.efi")];
const SYSTEM: [&str; 3] = ["vmlinuz", "initrd.img", "filesystem.squashfs"];
const MOST_EFI: u64 = 16 * MIB;
const MOST_SYSTEM: u64 = 4096 * MIB;
/// The free space that stays on the Windows drive.
const KEEP: u64 = 2048 * MIB;

/// What this operation needs from Windows, besides `WinHost`.
pub trait RescueHost {
    /// The paths of the disks of this PC.
    fn disks(&self) -> Vec<String>;
    /// The drive of Windows ("C:") and its root folder.
    fn system_drive(&self) -> Result<(String, PathBuf), Fail>;
    /// The full path of icacls.exe.
    fn icacls(&self) -> PathBuf;
}

#[derive(Debug, Clone)]
pub struct Wanted {
    add: bool,
    /// The root folder of the rescue stick. Empty for a removal.
    source: String,
    /// The PC starts the rescue system one time at the next start.
    once: bool,
    undo: String,
}

pub(super) fn parse(o: &Map<String, Value>) -> Result<Wanted, Fail> {
    let add = match o.get("action").and_then(Value::as_str) {
        Some("add") => true,
        Some("remove") => false,
        _ => return Err(Fail::protocol("`action` is not add or remove.")),
    };
    let source = match o.get("source") {
        Some(v) if add => pc_start::full_path(v, "source")?,
        None if !add => String::new(),
        _ => return Err(Fail::protocol("`source` belongs to `add`, and `add` needs it.")),
    };
    let once = match o.get("once") {
        None => false,
        Some(Value::Bool(b)) if add => *b,
        _ => return Err(Fail::protocol("`once` is not valid here.")),
    };
    let undo = pc_start::full_path(o.get("undo").unwrap_or(&Value::Null), "undo")?;
    Ok(Wanted { add, source, once, undo })
}

/// The files of a rescue stick: their sizes and the ID of the build.
#[derive(Debug, PartialEq)]
struct Stick {
    id: String,
    efi: u64,
    system: u64,
    sizes: Vec<u64>,
}

fn file_size(path: &Path, most: u64) -> Option<u64> {
    let m = fs::symlink_metadata(path).ok()?;
    (m.is_file() && m.len() > 0 && m.len() <= most).then(|| m.len())
}

fn stick(root: &Path) -> Option<Stick> {
    let mut s = Stick { id: String::new(), efi: 0, system: 0, sizes: Vec::new() };
    for (from, _) in EFI {
        let n = file_size(&root.join("EFI").join("BOOT").join(from), MOST_EFI)?;
        s.efi += n;
        s.sizes.push(n);
    }
    for name in SYSTEM {
        let n = file_size(&root.join("live").join(name), MOST_SYSTEM)?;
        s.system += n;
        s.sizes.push(n);
    }
    let mut ids = fs::read_dir(root.join("live")).ok()?.filter_map(|e| e.ok()?.file_name().into_string().ok()?.strip_prefix("conqueror-rescue-").map(String::from));
    let id = ids.next()?;
    // the ID goes into grub.cfg, so only the characters of a GUID
    let good = id.len() == 36 && id.bytes().all(|c| c.is_ascii_hexdigit() || c == b'-');
    (good && ids.next().is_none()).then(|| {
        s.id = id;
        s
    })
}

fn grub_cfg(id: &str, windows_part: &str) -> String {
    let base = format!(
        "boot=rescue cqr.host={windows_part} cqr.dir=/{FOLDER} quiet loglevel=3 noresume raid=noautodetect systemd.gpt_auto=0 systemd.swap=0 systemd.hostname=conqueror-rescue"
    );
    let mut t = format!("{MARK}\nset default=0\nset timeout=5\ninsmod all_video\ninsmod part_gpt\ninsmod ntfs\nset gfxpayload=keep\n");
    t += &format!("search --no-floppy --set=root --file /{FOLDER}/live/conqueror-rescue-{id}\nset base=\"{base}\"\n");
    for (title, more) in [("Conqueror rescue system", ""), ("Conqueror rescue system, safe graphics", " nomodeset")] {
        t += &format!("menuentry \"{title}\" {{\n    linux /{FOLDER}/live/vmlinuz $base{more}\n    initrd /{FOLDER}/live/initrd.img\n}}\n");
    }
    t + "menuentry \"Restart the PC\" { reboot }\nmenuentry \"Power off\" { halt }\n"
}

/// A partition of this PC and its GPT GUID.
struct Found {
    start: u64,
    guid: String,
    bitlocker: bool,
    volume: pc_start::Volume,
}

/// The first partition that `wanted` accepts, over all GPT disks.
fn partition(sys: &dyn Sys, win: &dyn WinHost, disks: &[String], wanted: &dyn Fn(&str, &pc_start::Volume) -> bool) -> Result<Option<Found>, Fail> {
    for path in disks {
        let Ok(dev) = sys.open(path, 512) else { continue };
        let t = table::read(&*dev);
        if t.style != Style::Gpt {
            continue;
        }
        let Some(g) = t.gpt() else { continue };
        for e in g.entries.iter().filter(|e| e.type_guid != [0; 16]) {
            let start = e.first_lba * u64::from(dev.sector());
            let guid = guid_text(&e.guid);
            let volume = win.volume(path, start)?.unwrap_or_default();
            if !wanted(&guid, &volume) {
                continue;
            }
            let mut first = vec![0u8; dev.sector() as usize];
            dev.read_at(start, &mut first)?;
            return Ok(Some(Found { start, guid, bitlocker: first.get(3..11) == Some(b"-FVE-FS-"), volume }));
        }
    }
    Ok(None)
}

/// The GUID of the partition of the entry that started this PC.
fn current_partition(s: &Snapshot) -> Option<String> {
    let v = s.entry(s.current()?)?;
    LoadOption::parse(&v.data)?.partition()
}

/// The numbers of the entries that start our file.
fn ours(s: &Snapshot) -> Vec<u16> {
    s.entries().filter(|(_, v)| LoadOption::parse(&v.data).and_then(|o| o.file()).is_some_and(|f| f.eq_ignore_ascii_case(ENTRY_FILE))).map(|(n, _)| n).collect()
}

fn our_config(path: &Path) -> bool {
    let mut b = [0u8; 64];
    let n = fs::File::open(path).and_then(|mut f| f.read(&mut b)).unwrap_or(0);
    b[..n].starts_with(MARK.as_bytes())
}

struct Ready<'a> {
    rescue: &'a dyn RescueHost,
    vars: Box<dyn Vars>,
    now: Snapshot,
    checks: Checks,
    made: Made,
    stick: Option<Stick>,
    esp: PathBuf,
    folder: PathBuf,
    windows_part: String,
    hash: String,
}

fn prepare<'a>(sys: &dyn Sys, host: &'a dyn Host, w: &Wanted) -> Result<Ready<'a>, Fail> {
    let (win, rescue) = host
        .windows()
        .and_then(|win| Some((win, win.rescue()?)))
        .ok_or_else(|| Fail::unsupported("Only Windows puts the rescue system on the PC."))?;
    let vars = host.vars()?;
    if !vars.uefi() {
        return Err(Fail::unsupported("This PC started in BIOS mode. Use a rescue stick."));
    }
    let now = Snapshot::read(&*vars)?;
    let mut checks = Checks::default();
    let disks = rescue.disks();
    let (letter, drive) = rescue.system_drive()?;
    let folder = drive.join(FOLDER);

    // the EFI system partition that started this PC
    let boot_guid = current_partition(&now);
    let esp = match &boot_guid {
        Some(g) => partition(sys, win, &disks, &|guid, _| guid == g)?,
        None => None,
    };
    let esp = match esp {
        Some(e) if !e.volume.root.is_empty() && e.volume.fs.eq_ignore_ascii_case("FAT32") && Path::new(&e.volume.root).join("EFI").is_dir() => e,
        _ => return Err(Fail::check("esp", "Conqueror can't find the EFI system partition that started this PC.")),
    };
    let esp_root = PathBuf::from(&esp.volume.root);
    let windows = partition(sys, win, &disks, &|_, v| v.letter.as_deref().is_some_and(|l| l.eq_ignore_ascii_case(&letter)))?;
    let Some(windows) = windows else {
        return Err(Fail::check("windows", format!("Conqueror can't find the partition of drive {letter} on a GPT disk.")));
    };

    let installed = ours(&now);
    let cfg = esp_root.join("boot").join("grub").join("grub.cfg");
    let mut made = Made { writes: Vec::new(), checks: Checks::default() };
    let mut found = None;
    if w.add {
        if win.machine() != 0x8664 {
            checks.fail("arch", "The rescue system is for PCs with a 64-bit Intel or AMD processor.", "Use a PC of that kind.");
        }
        if windows.bitlocker {
            checks.fail("bitlocker", format!("BitLocker protects drive {letter}, so the rescue system can't start from it."), "Use a rescue stick, or turn BitLocker off first.");
        }
        if !windows.volume.fs.eq_ignore_ascii_case("NTFS") {
            checks.fail("format", format!("Drive {letter} doesn't have NTFS."), "Use a rescue stick.");
        }
        if !installed.is_empty() || folder.exists() || esp_root.join("EFI").join(FOLDER).exists() {
            checks.fail("present", "The rescue system, or a part of it, is on this PC already.", "Remove it first.");
        }
        if cfg.exists() {
            checks.fail("config", "The EFI system partition has a boot\\grub\\grub.cfg of another system.", "Use a rescue stick.");
        }
        found = stick(Path::new(&w.source));
        match &found {
            None => checks.fail("source", "This folder is not a Conqueror rescue stick.", "Select the drive of a rescue stick."),
            Some(s) => {
                if esp.volume.free < s.efi + 2 * MIB {
                    checks.fail("space", format!("The EFI system partition has {} MiB free, and the start programs need {} MiB.", esp.volume.free / MIB, (s.efi + 2 * MIB).div_ceil(MIB)), "Use a rescue stick.");
                }
                if windows.volume.free < s.system + KEEP {
                    checks.fail("space", format!("Drive {letter} needs {} MiB free for the rescue system.", (s.system + KEEP).div_ceil(MIB)), "Remove files that you don't need.");
                }
                let need = (s.sizes[5] + 2560 * MIB).div_ceil(1024 * MIB);
                checks.warn("memory", format!("To restore drive {letter}, this PC needs about {need} GB of memory. With less memory, the rescue system reads from drive {letter}."));
                checks.warn("secureboot", "With Secure Boot, a few PCs refuse start programs of other systems. Then Windows starts as before.");
                start_entries::make(host, &now, &Change::Add { name: ENTRY_NAME.into(), partition: esp.guid.clone(), file: ENTRY_FILE.into() }, &mut made)?;
                // the general warnings of a new entry are not true here: we put the file there
                made.checks.0.retain(|c| c.status == "fail");
                checks.0.append(&mut made.checks.0);
            }
        }
    } else {
        if installed.is_empty() && !folder.exists() && !esp_root.join("EFI").join(FOLDER).exists() {
            checks.fail("present", "The rescue system is not on this PC.", "");
        }
        let order = now.order();
        if !installed.is_empty() && order.is_none() {
            checks.fail("damaged", "The start order of this PC is damaged, so Conqueror doesn't change it.", "Set the order in the firmware setup.");
        }
        if installed.iter().any(|n| now.current() == Some(*n)) {
            checks.fail("current", "The rescue entry started this PC.", "Start Windows with its own entry first.");
        }
        if checks.can_apply() {
            let order = order.unwrap_or_default();
            let left: Vec<u16> = order.iter().copied().filter(|n| !installed.contains(n)).collect();
            // the order first, then the entries
            if left != order {
                made.writes.push(start_entries::order_write(&now, &left));
            }
            if now.next().is_some_and(|n| installed.contains(&n)) {
                made.writes.push(("BootNext".into(), None));
            }
            for n in &installed {
                made.writes.push((crate::uefi::boot_name(*n), None));
            }
        }
    }
    if Path::new(&w.undo).exists() {
        checks.fail("copy", "The file for the old start values is there already.", "Give a new file.");
    }
    let read: Vec<Value> = now.vars.iter().map(|(n, v)| json!([n, v.attributes, v.data])).collect();
    let sizes = found.as_ref().map(|s| (s.id.clone(), s.sizes.clone()));
    let hash = pc_start::hash(&json!(["rescue_menu", w.add, w.source, w.once, w.undo, read, sizes, esp.start, windows.start, windows.guid, windows.bitlocker]));
    Ok(Ready { rescue, vars, now, checks, made, stick: found, esp: esp_root, folder, windows_part: windows.guid, hash })
}

pub(super) fn plan_json(sys: &dyn Sys, host: &dyn Host, w: &Wanted) -> Result<Value, Fail> {
    let r = prepare(sys, host, w)?;
    let kinds: &[&str] = if w.add { &["rescue_files", "rescue_entry"] } else { &["rescue_entry", "rescue_files"] };
    let steps = kinds.iter().enumerate().map(|(i, k)| json!({"n": i + 1, "kind": k})).collect();
    let bytes = r.stick.as_ref().map_or(0, |s| s.efi + s.system);
    Ok(pc_start::plan_value("rescue_menu", r.hash, &r.checks, steps, json!({"bytes": bytes})))
}

fn digest(path: &Path) -> Result<Vec<u8>, Fail> {
    let mut f = fs::File::open(path)?;
    let mut h = Sha256::new();
    let mut b = vec![0u8; MIB as usize];
    loop {
        let n = f.read(&mut b)?;
        if n == 0 {
            return Ok(h.finalize().to_vec());
        }
        h.update(&b[..n]);
    }
}

/// A new file with the data of `from`, flushed and read back.
fn copy(from: &Path, to: &Path, control: &Control) -> Result<(), Fail> {
    let mut source = fs::File::open(from)?;
    let mut target = fs::OpenOptions::new().write(true).create_new(true).open(to)?;
    let mut h = Sha256::new();
    let mut b = vec![0u8; MIB as usize];
    loop {
        control.go()?;
        let n = source.read(&mut b)?;
        if n == 0 {
            break;
        }
        h.update(&b[..n]);
        target.write_all(&b[..n])?;
    }
    target.sync_all()?;
    drop(target);
    if digest(to)? != h.finalize().to_vec() {
        return Err(Fail::new("verify", format!("The copy {} is different from its source.", to.display())));
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        // GRUB reads no compressed and no encrypted file
        if fs::metadata(to)?.file_attributes() & (0x800 | 0x4000) != 0 {
            return Err(Fail::new("check", format!("Windows compressed or encrypted {}, so the PC can't start from it.", to.display())));
        }
    }
    Ok(())
}

/// Only SYSTEM and the administrators change the folder. The users read it.
fn protect(icacls: &Path, folder: &Path) -> Result<(), Fail> {
    let mut c = Command::new(icacls);
    c.arg(folder).args(["/inheritance:r", "/grant:r", "*S-1-5-18:(OI)(CI)F", "*S-1-5-32-544:(OI)(CI)F", "*S-1-5-32-545:(OI)(CI)RX", "/Q"]);
    c.stdin(std::process::Stdio::null());
    #[cfg(windows)]
    std::os::windows::process::CommandExt::creation_flags(&mut c, 0x0800_0000); // CREATE_NO_WINDOW
    let out = c.output().map_err(|e| Fail::new("engine", format!("icacls didn't start: {e}")))?;
    if !out.status.success() {
        return Err(Fail::new("io", "Windows didn't protect the folder of the rescue system."));
    }
    Ok(())
}

fn put_files(r: &Ready, source: &Path, control: &Control) -> Result<(), Fail> {
    let s = r.stick.as_ref().ok_or_else(|| Fail::protocol("The source isn't a rescue stick."))?;
    fs::create_dir(&r.folder)?;
    protect(&r.rescue.icacls(), &r.folder)?;
    let live = r.folder.join("live");
    fs::create_dir(&live)?;
    for name in SYSTEM {
        copy(&source.join("live").join(name), &live.join(name), control)?;
    }
    fs::File::create(live.join(format!("conqueror-rescue-{}", s.id)))?.sync_all()?;
    let license = source.join("LICENSES.txt");
    if file_size(&license, MIB).is_some() {
        copy(&license, &r.folder.join("LICENSES.txt"), control)?;
    }
    let efi = r.esp.join("EFI").join(FOLDER);
    fs::create_dir(&efi)?;
    for (from, to) in EFI {
        copy(&source.join("EFI").join("BOOT").join(from), &efi.join(to), control)?;
    }
    let grub = r.esp.join("boot").join("grub");
    fs::create_dir_all(&grub)?;
    let mut cfg = fs::OpenOptions::new().write(true).create_new(true).open(grub.join("grub.cfg"))?;
    cfg.write_all(grub_cfg(&s.id, &r.windows_part).as_bytes())?;
    cfg.sync_all()?;
    Ok(())
}

/// Removes our files and no other one: each by its name, and a folder only when it is empty. Returns what stayed.
fn remove_files(esp: &Path, folder: &Path) -> Vec<String> {
    let mut stayed = Vec::new();
    let mut file = |p: PathBuf| {
        if let Err(e) = fs::remove_file(&p) {
            if e.kind() != std::io::ErrorKind::NotFound {
                stayed.push(p.display().to_string());
            }
        }
    };
    let efi = esp.join("EFI").join(FOLDER);
    for (_, to) in EFI {
        file(efi.join(to));
    }
    let grub = esp.join("boot").join("grub");
    if our_config(&grub.join("grub.cfg")) {
        file(grub.join("grub.cfg"));
    }
    let live = folder.join("live");
    for name in SYSTEM {
        file(live.join(name));
    }
    if let Ok(list) = fs::read_dir(&live) {
        for e in list.flatten().filter(|e| e.file_name().to_string_lossy().starts_with("conqueror-rescue-")) {
            file(e.path());
        }
    }
    file(folder.join("LICENSES.txt"));
    for dir in [efi, grub, esp.join("boot"), live, folder.to_path_buf()] {
        // fails for a folder that has other files, and that is correct
        let _ = fs::remove_dir(dir);
    }
    stayed
}

fn write_vars(vars: &dyn Vars, writes: &[start_entries::Write1]) -> Result<(), Fail> {
    for (name, var) in writes {
        vars.set(name, var.as_ref()).map_err(|e| Fail::new(e.code, format!("{name} can't be written: {}", e.text)))?;
        if vars.get(name)? != *var {
            return Err(Fail::new("verify", format!("The PC didn't keep the value of {name}.")));
        }
    }
    Ok(())
}

pub(super) fn apply(sys: &dyn Sys, host: &dyn Host, w: &Wanted, planned: &str, control: &Control) -> Result<Value, Fail> {
    let mut r = prepare(sys, host, w)?;
    if r.hash != planned {
        return Err(Fail::new("changed", "The PC or the rescue stick changed after the plan. Nothing changed."));
    }
    r.checks.refuse()?;
    control.go()?;
    start_entries::save(&w.undo, &start_entries::saved(&r.now, &r.made.writes))?;
    if !w.add {
        // the entry goes before its files: the PC never has an entry without a file
        write_vars(&*r.vars, &r.made.writes)?;
        let stayed = remove_files(&r.esp, &r.folder);
        let present = r.folder.exists() || r.esp.join("EFI").join(FOLDER).exists();
        return Ok(json!({"removed": true, "undo": w.undo, "stayed": stayed, "left": present}));
    }
    // `present` of the checks: none of our folders was there, so a failure can remove them
    if let Err(e) = put_files(&r, Path::new(&w.source), control) {
        remove_files(&r.esp, &r.folder);
        return Err(Fail::new(e.code, format!("{} Conqueror removed the new files, and the start menu didn't change.", e.text)));
    }
    let number = r.made.writes.first().and_then(|(n, _)| crate::uefi::boot_number(n));
    if let Err(e) = write_vars(&*r.vars, &r.made.writes) {
        // The order is the last write. When the entry is not in the order, it and the files can go.
        let now = Snapshot::read(&*r.vars)?;
        if number.is_some_and(|n| !now.order().unwrap_or_default().contains(&n)) {
            if let Some((name, _)) = r.made.writes.first() {
                let _ = r.vars.set(name, None);
            }
            remove_files(&r.esp, &r.folder);
        }
        return Err(e);
    }
    let mut once = false;
    let mut warning = String::new();
    if let (true, Some(n)) = (w.once, number) {
        let now = Snapshot::read(&*r.vars)?;
        r.made.writes.clear();
        start_entries::make(host, &now, &Change::Next(Some(n)), &mut r.made)?;
        match write_vars(&*r.vars, &r.made.writes) {
            Ok(()) => once = true,
            Err(e) => warning = format!("The entry is in the start menu, but the PC doesn't start it next: {}", e.text),
        }
    }
    Ok(json!({"added": true, "number": number, "once": once, "warning": warning, "undo": w.undo}))
}
