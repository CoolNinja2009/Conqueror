//! The two operations that change how the PC starts: `start_entries` (the variables of UEFI, start_entries.rs) and `win_start` (the
//! start files of Windows, win_start.rs). This file has their requests, their answers and what they need from the system.
//! Neither one writes to a disk through the writer, so they have no fence.
use std::path::{Path, PathBuf};
use std::sync::Arc;

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};

use super::dev::Sys;
use super::plan::Check;
use super::request::{self, object, text, Op, Request, Source};
use super::run::Control;
use super::{event, newpc, rescue_menu, start_entries, win_start, win_usb};
use crate::job::{Fail, Out};
use crate::table::{self, Style};
use crate::uefi::Vars;

/// A partition with a GUID that the request names.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Place {
    pub number: u32,
    /// The first sector and the count of sectors.
    pub start: u64,
    pub sectors: u64,
    /// The type is the EFI system partition.
    pub esp: bool,
}

/// What these operations need from the system (`Sys::pc_start`).
pub trait Host {
    fn vars(&self) -> Result<Box<dyn Vars>, Fail>;
    /// Each GPT partition of the PC with this GUID, as the table has it.
    fn partitions(&self, guid: &[u8; 16]) -> Result<Vec<Place>, Fail>;
    /// The parts of Windows. None on other systems.
    fn windows(&self) -> Option<&dyn WinHost> {
        None
    }
    /// A path to the root folder of the file system of the partition at `start`. None: the system can't open its files.
    fn root(&self, disk: &str, start: u64) -> Result<Option<String>, Fail> {
        let Some(win) = self.windows() else { return Ok(None) };
        Ok(win.volume(disk, start)?.map(|v| v.root).filter(|r| !r.is_empty()))
    }
}

/// The file system of a partition, as Windows sees it.
#[derive(Debug, Clone, Default)]
pub struct Volume {
    /// A path to its root folder that needs no drive letter, with the last backslash.
    pub root: String,
    /// "NTFS", "FAT32" and so on. Empty: Windows cannot read it.
    pub fs: String,
    pub free: u64,
    /// The drive letter that it has, as "S:".
    pub letter: Option<String>,
}

/// A drive letter for as long as the value lives.
pub trait Mounted {
    /// "S:"
    fn letter(&self) -> &str;
}

pub trait WinHost {
    /// The machine of this PC, as a PE file has it (0x8664, 0xAA64, 0x14C).
    fn machine(&self) -> u16;
    fn volume(&self, disk: &str, start: u64) -> Result<Option<Volume>, Fail>;
    fn mount(&self, volume: &Volume) -> Result<Box<dyn Mounted>, Fail>;
    /// The full path of bcdboot.exe.
    fn bcdboot(&self) -> PathBuf;
    /// The full path of bcdedit.exe.
    fn bcdedit(&self) -> PathBuf;
    /// For `rescue_menu`. None: this system can't do it.
    fn rescue(&self) -> Option<&dyn rescue_menu::RescueHost> {
        None
    }
    /// The full path of DISM: next to bcdboot.
    fn dism(&self) -> PathBuf {
        let boot = self.bcdboot();
        boot.with_file_name("dism").with_extension(boot.extension().unwrap_or_default())
    }
    /// What `win_usb` needs. None: a test without it.
    fn installer(&self) -> Option<&dyn super::win_usb::Installer> {
        None
    }
}

/// The partitions with a GUID on the disks at these paths. A disk that does not open has none.
pub fn places(sys: &dyn Sys, disks: &[String], guid: &[u8; 16]) -> Vec<Place> {
    const ESP: [u8; 16] = [0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B];
    let mut found = Vec::new();
    for path in disks {
        let Ok(dev) = sys.open(path, 512) else { continue };
        let t = table::read(&*dev);
        if t.style != Style::Gpt {
            continue;
        }
        let Some(g) = t.gpt() else { continue };
        for e in g.entries.iter().filter(|e| e.guid == *guid && e.type_guid != [0; 16] && e.last_lba >= e.first_lba) {
            found.push(Place { number: e.n, start: e.first_lba, sectors: e.last_lba - e.first_lba + 1, esp: e.type_guid == ESP });
        }
    }
    found
}

#[derive(Debug, Clone)]
pub enum Wanted {
    Entries(start_entries::Wanted),
    Windows(win_start::Wanted),
    Rescue(rescue_menu::Wanted),
    NewPc(newpc::Wanted),
    Usb(win_usb::Wanted),
}

/// The full path of a file or folder, and never of a device.
pub(super) fn full_path(v: &Value, what: &str) -> Result<String, Fail> {
    let p = text(v, what)?;
    let device = ["/dev/", "/proc/", "/sys/", "\\\\.\\", "\\\\?\\"].iter().any(|d| p.starts_with(d));
    if device || !Path::new(&p).is_absolute() {
        return Err(Fail::protocol(format!("{what} needs a full path, and it can't be a device.")));
    }
    Ok(p)
}

/// The request of one of these operations. None: `op` is another one.
pub fn parse(v: &Value) -> Result<Option<Request>, Fail> {
    let (op, known): (Op, &[&str]) = match v["op"].as_str() {
        Some("start_entries") => (Op::StartEntries, &["change", "restore", "undo"]),
        Some("win_start") => (Op::WinStart, &["windows", "firmware", "targets", "number", "start", "undo"]),
        Some("rescue_menu") => (Op::RescueMenu, &["action", "source", "once", "undo"]),
        Some("newpc") => (Op::NewPc, &["targets", "number", "start", "drivers", "undo", "work", "restore"]),
        Some("win_usb") => (Op::WinUsb, &["targets", "file", "index"]),
        _ => return Ok(None),
    };
    let all = [&["v", "do", "op", "plan"], known].concat();
    let o = object(v, "the request", &all)?;
    if v["v"] != 1 {
        return Err(Fail::protocol("The version of the request is not 1."));
    }
    let apply = match v["do"].as_str() {
        Some("plan") => false,
        Some("apply") => true,
        _ => return Err(Fail::protocol("`do` is not identify, plan or apply.")),
    };
    let (wanted, targets) = match op {
        Op::StartEntries => (Wanted::Entries(start_entries::parse(o)?), Vec::new()),
        Op::RescueMenu => (Wanted::Rescue(rescue_menu::parse(o)?), Vec::new()),
        _ => {
            let targets = request::list(&v["targets"], "targets", 1)?.iter().map(|t| request::disk(t, false)).collect::<Result<Vec<_>, _>>()?;
            if targets.is_empty() {
                return Err(Fail::protocol("The request has no target."));
            }
            let wanted = match op {
                Op::NewPc => Wanted::NewPc(newpc::parse(o)?),
                Op::WinUsb => Wanted::Usb(win_usb::parse(v)?),
                _ => Wanted::Windows(win_start::parse(o)?),
            };
            (wanted, targets)
        }
    };
    Ok(Some(Request {
        apply,
        op,
        source: Source::PcStart(Arc::new(wanted)),
        targets,
        parts: Vec::new(),
        grow: None,
        used: false,
        clean: false,
        new_ids: false,
        check: true,
        delta: false,
        skip_bad: false,
        gpt: false,
        efi: 0,
        plan: o.get("plan").map_or(Ok(String::new()), |p| text(p, "plan"))?,
        change: None,
    }))
}

/// The checks of a plan.
#[derive(Default)]
pub(super) struct Checks(pub Vec<Check>);
impl Checks {
    pub fn warn(&mut self, id: &'static str, detail: impl Into<String>) {
        self.0.push(Check { id, status: "warn", detail: detail.into(), fix: String::new() });
    }
    pub fn fail(&mut self, id: &'static str, detail: impl Into<String>, fix: &str) {
        self.0.push(Check { id, status: "fail", detail: detail.into(), fix: fix.into() });
    }
    pub fn can_apply(&self) -> bool {
        self.0.iter().all(|c| c.status != "fail")
    }
    /// The error of an apply with a failed check.
    pub fn refuse(&self) -> Result<(), Fail> {
        match self.0.iter().find(|c| c.status == "fail") {
            Some(c) => Err(Fail::check(c.id, c.detail.clone())),
            None => Ok(()),
        }
    }
}

/// The hash of a plan: of each value that it read, in a fixed form.
pub(super) fn hash(of: &Value) -> String {
    Sha256::digest(of.to_string().as_bytes()).iter().map(|b| format!("{b:02x}")).collect()
}

/// The event `plan`, with the members that the events of all operations have.
pub(super) fn plan_value(op: &str, hash: String, checks: &Checks, steps: Vec<Value>, more: Value) -> Value {
    let list: Vec<Value> = checks.0.iter().map(|c| json!({"id": c.id, "status": c.status, "detail": c.detail, "fix": c.fix})).collect();
    let mut o = Map::from_iter([
        ("event".to_string(), json!("plan")),
        ("op".to_string(), json!(op)),
        ("plan".to_string(), json!(hash)),
        ("can_apply".to_string(), json!(checks.can_apply())),
        ("loses_data".to_string(), json!(false)),
        ("steps".to_string(), json!(steps)),
        ("parts".to_string(), json!([])),
        ("min".to_string(), json!(0)),
        ("checks".to_string(), json!(list)),
    ]);
    if let Value::Object(m) = more {
        o.extend(m);
    }
    Value::Object(o)
}

fn host(sys: &dyn Sys) -> Result<&dyn Host, Fail> {
    sys.pc_start().ok_or_else(|| Fail::unsupported("Conqueror can't change how this PC starts on this system."))
}

/// The event `plan` of a request.
pub(super) fn plan_json(sys: &dyn Sys, request: &Request, wanted: &Wanted) -> Result<Value, Fail> {
    match wanted {
        Wanted::Entries(w) => start_entries::plan_json(host(sys)?, w),
        Wanted::Windows(w) => win_start::plan_json(sys, host(sys)?, request, w),
        Wanted::Rescue(w) => rescue_menu::plan_json(sys, host(sys)?, w),
        Wanted::NewPc(w) => newpc::plan_json(sys, host(sys)?, request, w),
        Wanted::Usb(w) => win_usb::plan_json(sys, host(sys)?, w),
    }
}

/// The members of the event `done`.
pub(super) fn apply(sys: &dyn Sys, request: &Request, wanted: &Wanted, control: &Control, out: &Out) -> Result<Value, Fail> {
    match wanted {
        Wanted::Entries(w) => start_entries::apply(host(sys)?, w, &request.plan, control),
        Wanted::Windows(w) => win_start::apply(sys, host(sys)?, request, w, control),
        Wanted::Rescue(w) => rescue_menu::apply(sys, host(sys)?, w, &request.plan, control),
        Wanted::NewPc(w) => newpc::apply(sys, host(sys)?, request, w, control),
        Wanted::Usb(w) => win_usb::apply(sys, host(sys)?, request, w, control, out),
    }
}

pub(super) fn answer(sys: &dyn Sys, request: &Request, wanted: &Wanted, control: &Control, out: &Out) -> Result<(), Fail> {
    let (name, body) = if request.apply { ("done", apply(sys, request, wanted, control, out)?) } else { ("plan", plan_json(sys, request, wanted)?) };
    event(out, name, body);
    Ok(())
}
