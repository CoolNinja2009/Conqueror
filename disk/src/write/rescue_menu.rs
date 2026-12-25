//! The operation `rescue_menu`: puts the Conqueror rescue system on a partition of this PC and adds a start entry, or removes both.
//! Windows with UEFI only. The design is feature 232 of docs/plans/m24-disk-suite.md.
//!
//! The partition is a FAT32 partition with the name CQRESCUE that the user made. It gets the same files as a rescue stick, so the
//! system starts from it as from the stick. No other partition changes: not the EFI system partition, not the drive of Windows.
//! (The signed GRUB reads no NTFS with Secure Boot, so the files can't be on the drive of Windows.)
//! The new start entry goes to the end of the start order, so the PC starts Windows as before.
use std::fs;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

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
/// The name of the partition.
const LABEL: &str = "CQRESCUE";
const ENTRY_NAME: &str = "Conqueror rescue";
const ENTRY_FILE: &str = "\\EFI\\BOOT\\BOOTX64.EFI";
/// This file says that Conqueror put the system here. A removal deletes only from a partition that has it, never from a stick.
const HERE: &str = "ConquerorRescue.txt";
const EFI: [&str; 3] = ["BOOTX64.EFI", "grubx64.efi", "mmx64.efi"];
const SYSTEM: [&str; 3] = ["vmlinuz", "initrd.img", "filesystem.squashfs"];
const MOST_EFI: u64 = 16 * MIB;
/// The most that one file of FAT32 can have.
const MOST_SYSTEM: u64 = 4095 * MIB;

/// What this operation needs from Windows, besides `WinHost`.
pub trait RescueHost {
    /// The paths of the disks of this PC.
    fn disks(&self) -> Vec<String>;
    /// The name of a volume.
    fn label(&self, volume: &pc_start::Volume) -> String;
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

/// The files of a rescue stick: their sizes.
#[derive(Debug, PartialEq)]
struct Stick {
    total: u64,
    sizes: Vec<u64>,
}

fn file_size(path: &Path, most: u64) -> Option<u64> {
    let m = fs::symlink_metadata(path).ok()?;
    (m.is_file() && m.len() > 0 && m.len() <= most).then(|| m.len())
}

fn stick(root: &Path) -> Option<Stick> {
    let mut s = Stick { total: 0, sizes: Vec::new() };
    let efi = EFI.iter().map(|n| (root.join("EFI").join("BOOT").join(n), MOST_EFI));
    for (path, most) in efi.chain(SYSTEM.iter().map(|n| (root.join("live").join(n), MOST_SYSTEM))) {
        let n = file_size(&path, most)?;
        s.total += n;
        s.sizes.push(n);
    }
    Some(s)
}

fn grub_cfg(part: &str) -> String {
    let base = format!(
        "boot=rescue cqr.part={part} quiet loglevel=3 noresume raid=noautodetect systemd.gpt_auto=0 systemd.swap=0 systemd.hostname=conqueror-rescue"
    );
    let mut t = String::from("# Conqueror rescue menu on this PC\nset default=0\nset timeout=5\ninsmod all_video\ninsmod part_gpt\ninsmod fat\nset gfxpayload=keep\n");
    t += &format!("search --no-floppy --set=root --file /live/conqueror-rescue-{part}\nset base=\"{base}\"\n");
    for (title, more) in [("Conqueror rescue system", ""), ("Conqueror rescue system, safe graphics", " nomodeset")] {
        t += &format!("menuentry \"{title}\" {{\n    linux /live/vmlinuz $base{more}\n    initrd /live/initrd.img\n}}\n");
    }
    t + "menuentry \"Restart the PC\" { reboot }\nmenuentry \"Power off\" { halt }\n"
}

/// A partition with the name of the rescue system.
struct Found {
    start: u64,
    guid: String,
    volume: pc_start::Volume,
}

/// Each FAT32 partition with the name CQRESCUE on a GPT disk.
fn partitions(sys: &dyn Sys, win: &dyn WinHost, rescue: &dyn RescueHost) -> Result<Vec<Found>, Fail> {
    let mut found = Vec::new();
    for path in rescue.disks() {
        let Ok(dev) = sys.open(&path, 512) else { continue };
        let t = table::read(&*dev);
        if t.style != Style::Gpt {
            continue;
        }
        let Some(g) = t.gpt() else { continue };
        for e in g.entries.iter().filter(|e| e.type_guid != [0; 16]) {
            let start = e.first_lba * u64::from(dev.sector());
            let Some(volume) = win.volume(&path, start)? else { continue };
            if !volume.root.is_empty() && volume.fs.eq_ignore_ascii_case("FAT32") && rescue.label(&volume).eq_ignore_ascii_case(LABEL) {
                found.push(Found { start, guid: guid_text(&e.guid), volume });
            }
        }
    }
    Ok(found)
}

/// Only what Windows itself puts on a new partition.
fn empty(root: &Path) -> bool {
    let Ok(list) = fs::read_dir(root) else { return false };
    // an entry that Windows can't read counts as a file
    list.into_iter().all(|e| e.is_ok_and(|e| ["System Volume Information", "$RECYCLE.BIN"].iter().any(|n| e.file_name().eq_ignore_ascii_case(n))))
}

/// The numbers of our entries for a partition.
fn ours(s: &Snapshot, part: &str) -> Vec<u16> {
    s.entries()
        .filter(|(_, v)| LoadOption::parse(&v.data).is_some_and(|o| o.description == ENTRY_NAME && o.partition().is_some_and(|p| p.eq_ignore_ascii_case(part))))
        .map(|(n, _)| n)
        .collect()
}

struct Ready {
    vars: Box<dyn Vars>,
    now: Snapshot,
    checks: Checks,
    made: Made,
    stick: Option<Stick>,
    /// The partition that gets the files, or loses them.
    target: Option<Found>,
    hash: String,
}

fn prepare(sys: &dyn Sys, host: &dyn Host, w: &Wanted) -> Result<Ready, Fail> {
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
    let mut made = Made { writes: Vec::new(), checks: Checks::default() };
    let all = partitions(sys, win, rescue)?;
    let installed: Vec<&Found> = all.iter().filter(|f| Path::new(&f.volume.root).join(HERE).is_file()).collect();
    let mut found = None;
    let target = if w.add {
        if win.machine() != 0x8664 {
            checks.fail("arch", "The rescue system is for PCs with a 64-bit Intel or AMD processor.", "Use a PC of that kind.");
        }
        if !installed.is_empty() {
            checks.fail("present", "The rescue system is on this PC already.", "Remove it first.");
        }
        let free: Vec<&Found> = all.iter().filter(|f| empty(Path::new(&f.volume.root))).collect();
        let target = match free[..] {
            [one] => Some(one),
            [] => {
                if installed.is_empty() {
                    checks.fail("partition", "This PC has no empty FAT32 partition with the name CQRESCUE.", "In Disks, make one of at least 1 GB, then try again.");
                }
                None
            }
            _ => {
                checks.fail("twin", "This PC has two empty partitions with the name CQRESCUE.", "Give one of them another name.");
                None
            }
        };
        found = stick(Path::new(&w.source));
        if found.is_none() {
            checks.fail("source", "This folder is not a Conqueror rescue stick.", "Select the drive of a rescue stick.");
        }
        if let (Some(s), Some(t)) = (&found, target) {
            let need = s.total + 16 * MIB;
            if t.volume.free < need {
                checks.fail("space", format!("The partition CQRESCUE has {} MiB free, and the rescue system needs {} MiB.", t.volume.free / MIB, need.div_ceil(MIB)), "Make a larger partition.");
            }
            if t.volume.letter.is_some() {
                checks.warn("letter", "The partition has a drive letter. Remove it in Disks, so no program changes the rescue system.");
            }
            checks.warn("secureboot", "Some PCs start only from their EFI system partition, or refuse other start programs. Then Windows starts as before.");
            start_entries::make(host, &now, &Change::Add { name: ENTRY_NAME.into(), partition: t.guid.clone(), file: ENTRY_FILE.into() }, &mut made)?;
            // the general warnings of a new entry are not true here: we put the file there
            made.checks.0.retain(|c| c.status == "fail");
            checks.0.append(&mut made.checks.0);
        }
        target
    } else {
        let target = installed.first().copied();
        match target {
            None => checks.fail("present", "The rescue system is not on this PC.", ""),
            // a clone of the disk has the same files and the same partition GUID: the start entry can mean each of them
            Some(_) if installed.len() > 1 => {
                checks.fail("twin", "Two partitions of this PC have the rescue system. One of them can be on a copy of the disk.", "Disconnect the disk with the copy, then try again.");
            }
            Some(t) => {
                let numbers = ours(&now, &t.guid);
                let order = now.order();
                if !numbers.is_empty() && order.is_none() {
                    checks.fail("damaged", "The start order of this PC is damaged, so Conqueror doesn't change it.", "Set the order in the firmware setup.");
                }
                if numbers.iter().any(|n| now.current() == Some(*n)) {
                    checks.fail("current", "The rescue entry started this PC.", "Start Windows with its own entry first.");
                }
                if checks.can_apply() {
                    let order = order.unwrap_or_default();
                    let left: Vec<u16> = order.iter().copied().filter(|n| !numbers.contains(n)).collect();
                    // the order first, then the entries
                    if left != order {
                        made.writes.push(start_entries::order_write(&now, &left));
                    }
                    if now.next().is_some_and(|n| numbers.contains(&n)) {
                        made.writes.push(("BootNext".into(), None));
                    }
                    for n in &numbers {
                        made.writes.push((crate::uefi::boot_name(*n), None));
                    }
                }
            }
        }
        target
    };
    if Path::new(&w.undo).exists() {
        checks.fail("copy", "The file for the old start values is there already.", "Give a new file.");
    }
    let read: Vec<Value> = now.vars.iter().map(|(n, v)| json!([n, v.attributes, v.data])).collect();
    let sizes = found.as_ref().map(|s| s.sizes.clone());
    let place = target.map(|t| (t.start, t.guid.clone()));
    let hash = pc_start::hash(&json!(["rescue_menu", w.add, w.source, w.once, w.undo, read, sizes, place]));
    let target = target.map(|t| Found { start: t.start, guid: t.guid.clone(), volume: t.volume.clone() });
    Ok(Ready { vars, now, checks, made, stick: found, target, hash })
}

pub(super) fn plan_json(sys: &dyn Sys, host: &dyn Host, w: &Wanted) -> Result<Value, Fail> {
    let r = prepare(sys, host, w)?;
    let kinds: &[&str] = if w.add { &["rescue_files", "rescue_entry"] } else { &["rescue_entry", "rescue_files"] };
    let steps = kinds.iter().enumerate().map(|(i, k)| json!({"n": i + 1, "kind": k})).collect();
    let bytes = r.stick.as_ref().map_or(0, |s| s.total);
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
    Ok(())
}

fn put_files(source: &Path, root: &Path, part: &str, control: &Control) -> Result<(), Fail> {
    // the sign of a half copy too, so a removal finds it after a loss of power
    fs::File::create(root.join(HERE))?.write_all(b"Conqueror put its rescue system on this partition. Remove it with Conqueror.\r\n")?;
    let efi = root.join("EFI").join("BOOT");
    fs::create_dir_all(&efi)?;
    for name in EFI {
        copy(&source.join("EFI").join("BOOT").join(name), &efi.join(name), control)?;
    }
    let live = root.join("live");
    fs::create_dir(&live)?;
    for name in SYSTEM {
        copy(&source.join("live").join(name), &live.join(name), control)?;
    }
    fs::File::create(live.join(format!("conqueror-rescue-{part}")))?.sync_all()?;
    let license = source.join("LICENSES.txt");
    if file_size(&license, MIB).is_some() {
        copy(&license, &root.join("LICENSES.txt"), control)?;
    }
    let grub = root.join("boot").join("grub");
    fs::create_dir_all(&grub)?;
    let mut cfg = fs::OpenOptions::new().write(true).create_new(true).open(grub.join("grub.cfg"))?;
    cfg.write_all(grub_cfg(part).as_bytes())?;
    cfg.sync_all()?;
    Ok(())
}

/// Removes our files and no other one: each by its name, and a folder only when it is empty. The sign goes last, and only when all
/// other files went. Returns what stayed.
fn remove_files(root: &Path, part: &str) -> Vec<String> {
    let mut stayed = Vec::new();
    let mut file = |p: PathBuf| {
        if let Err(e) = fs::remove_file(&p) {
            if e.kind() != std::io::ErrorKind::NotFound {
                stayed.push(p.display().to_string());
            }
        }
    };
    let efi = root.join("EFI").join("BOOT");
    for name in EFI {
        file(efi.join(name));
    }
    let grub = root.join("boot").join("grub");
    file(grub.join("grub.cfg"));
    let live = root.join("live");
    for name in SYSTEM {
        file(live.join(name));
    }
    file(live.join(format!("conqueror-rescue-{part}")));
    file(root.join("LICENSES.txt"));
    if stayed.is_empty() && fs::remove_file(root.join(HERE)).is_err() {
        stayed.push(HERE.into());
    }
    for dir in [efi, root.join("EFI"), grub, root.join("boot"), live] {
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
    let target = r.target.take().ok_or_else(|| Fail::new("check", "The plan has no partition."))?;
    let root = PathBuf::from(&target.volume.root);
    start_entries::save(&w.undo, &start_entries::saved(&r.now, &r.made.writes))?;
    if !w.add {
        // the entry goes before its files: the PC never has an entry without a file
        write_vars(&*r.vars, &r.made.writes)?;
        let stayed = remove_files(&root, &target.guid);
        let left = !empty(&root);
        return Ok(json!({"removed": true, "undo": w.undo, "stayed": stayed, "left": left}));
    }
    // the partition was empty, so a failure can remove what is new
    if let Err(e) = put_files(Path::new(&w.source), &root, &target.guid, control) {
        remove_files(&root, &target.guid);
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
            remove_files(&root, &target.guid);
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
