//! `purge`: the erase commands of NVMe and ATA disks, and the end of the keys of an encrypted volume (`keys.rs`).
//!
//! The first part has pure functions: they make the commands and read the answers. The values come from the NVM Express Base and NVM Command
//! Set specifications (Identify, Format NVM, Sanitize) and from ACS (IDENTIFY DEVICE, the Security feature set).
//! The commands go to the disk only from `run`, after the plan and all checks of `change.rs`.
use std::io;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::{json, Map, Value};

use super::change::{no, Made, Out1, Part, Put, Stage, Stop};
use super::dev::{Facts, Sys};
use super::erase::{self, with, Pattern, Space, Work};
use super::plan::Check;
use super::request::{text, DiskReq};
use super::{event, keys};
use crate::dev::Dev;
use crate::job::Fail;
use crate::smart::ata::{self, word};
use crate::smart::bridge::{self, sat16, sat_registers, Data, Port};
use crate::smart::gate::Ata;

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Method {
    Auto,
    FormatUser,
    FormatCrypto,
    SanitizeBlock,
    SanitizeCrypto,
    SanitizeOverwrite,
    AtaSecure,
    AtaEnhanced,
    BitLocker,
    Luks,
}
use Method::*;

const NAMES: [(Method, &str); 10] = [
    (Auto, "auto"),
    (FormatUser, "nvme_format_user"),
    (FormatCrypto, "nvme_format_crypto"),
    (SanitizeBlock, "nvme_sanitize_block"),
    (SanitizeCrypto, "nvme_sanitize_crypto"),
    (SanitizeOverwrite, "nvme_sanitize_overwrite"),
    (AtaSecure, "ata_secure"),
    (AtaEnhanced, "ata_enhanced"),
    (BitLocker, "bitlocker_key"),
    (Luks, "luks_key"),
];
/// The commands that "auto" tries, the strongest first.
const NVME_ORDER: [Method; 4] = [SanitizeCrypto, SanitizeBlock, FormatCrypto, FormatUser];
const ATA_ORDER: [Method; 2] = [AtaEnhanced, AtaSecure];

impl Method {
    pub fn name(self) -> &'static str {
        NAMES.iter().find(|n| n.0 == self).map_or("", |n| n.1)
    }
    fn of(name: &str) -> Option<Method> {
        NAMES.iter().find(|n| n.1 == name).map(|n| n.0)
    }
    fn sanitize(self) -> bool {
        matches!(self, SanitizeBlock | SanitizeCrypto | SanitizeOverwrite)
    }
}

#[derive(Debug, Clone)]
pub struct Purge {
    pub method: Method,
    /// Only a key can have more than one.
    pub passes: u32,
    pub number: u32,
    pub start: Option<u64>,
}
impl Purge {
    /// The end of the keys of one volume, and not a command for a full disk.
    pub fn key(&self) -> bool {
        matches!(self.method, BitLocker | Luks)
    }
}

pub fn parse(o: &Map<String, Value>) -> Result<Purge, Fail> {
    let name = o.get("method").map_or_else(|| Err(Fail::protocol("`method` is missing.")), |v| text(v, "method"))?;
    let method = Method::of(&name).ok_or_else(|| Fail::protocol("`method` is not a method of a purge."))?;
    let passes = erase::passes(o)?;
    let mut p = Purge { method, passes, number: 0, start: None };
    if !p.key() && passes != 1 {
        return Err(Fail::protocol("A command of the disk takes one pass."));
    }
    (p.number, p.start) = erase::place(o, p.key())?;
    Ok(p)
}

// ---- NVMe -------------------------------------------------------------------------------------------------------------------------

/// One admin command of an NVMe disk.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Admin {
    pub opcode: u8,
    pub nsid: u32,
    pub cdw10: u32,
    pub cdw11: u32,
}

/// The call of the system that sends one admin command.
pub trait NvmePort: Send {
    /// The number of the namespace that the path names.
    fn nsid(&self) -> io::Result<u32>;
    fn admin(&self, c: &Admin, data: &mut [u8], seconds: u32) -> io::Result<()>;
}

/// The path for the commands of a disk.
pub enum Wire {
    Nvme(Box<dyn NvmePort>),
    Ata(Box<dyn Port>),
}

fn u32le(b: &[u8], at: usize) -> u32 {
    b.get(at..at + 4).and_then(|v| v.try_into().ok()).map_or(0, u32::from_le_bytes)
}

/// What Identify Controller tells about the erase commands.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Controller {
    pub serial: String,
    pub format: bool,
    /// An erase with Format NVM goes to all namespaces.
    pub format_all: bool,
    pub crypto: bool,
    pub sanitize: [bool; 3],
    pub namespaces: u32,
}
const CRYPTO: usize = 0;
const BLOCK: usize = 1;
const OVERWRITE: usize = 2;

pub fn controller(b: &[u8]) -> Option<Controller> {
    if b.len() < 4096 || b.iter().all(|c| *c == 0) {
        return None;
    }
    let (fna, cap) = (b[524], u32le(b, 328));
    Some(Controller {
        serial: String::from_utf8_lossy(&b[4..24]).trim_matches(|c: char| c.is_whitespace() || c == '\0').to_string(),
        format: b[256] & 2 != 0,
        format_all: fna & 3 != 0,
        crypto: fna & 4 != 0,
        sanitize: [cap & 1 != 0, cap & 2 != 0, cap & 4 != 0],
        namespaces: u32le(b, 516),
    })
}

/// Format NVM with the format that the namespace has now. `ns`: Identify Namespace.
pub fn format_command(ns: &[u8], nsid: u32, crypto: bool) -> Option<Admin> {
    let (flbas, dps) = (u32::from(*ns.get(26)?), u32::from(*ns.get(29)?));
    let index = flbas & 0xF | (flbas >> 5 & 3) << 4;
    // NLBAF counts from 0
    if ns.len() < 4096 || index > u32::from(ns[25]) || nsid == 0 || nsid == u32::MAX {
        return None;
    }
    let meta_at_end = flbas >> 4 & 1;
    let (protection, place) = (dps & 7, dps >> 3 & 1);
    let erase = if crypto { 2 } else { 1 };
    let cdw10 = index & 0xF | meta_at_end << 4 | protection << 5 | place << 8 | erase << 9 | (index >> 4) << 12;
    Some(Admin { opcode: 0x80, nsid, cdw10, cdw11: 0 })
}

/// Sanitize: with a check of each error by the disk (no "unrestricted exit"), and free blocks after it.
pub fn sanitize_command(m: Method) -> Option<Admin> {
    let cdw10 = match m {
        SanitizeBlock => 2,
        // one pass of zeros
        SanitizeOverwrite => 3 | 1 << 4,
        SanitizeCrypto => 4,
        _ => return None,
    };
    Some(Admin { opcode: 0x84, nsid: 0, cdw10, cdw11: 0 })
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Sanitize {
    Never,
    Done,
    /// Of 65536.
    Runs(u16),
    Failed,
}

/// The log page 81h: the state of the last sanitize, the action of its command, and the time of each kind in seconds.
pub fn sanitize_log(b: &[u8]) -> Option<(Sanitize, u32, [Option<u32>; 3])> {
    if b.len() < 32 {
        return None;
    }
    let state = match b[2] & 7 {
        0 => Sanitize::Never,
        1 | 4 => Sanitize::Done,
        2 => Sanitize::Runs(u16::from_le_bytes([b[0], b[1]])),
        3 => Sanitize::Failed,
        _ => return None,
    };
    let time = |at| Some(u32le(b, at)).filter(|t| *t != u32::MAX);
    Some((state, u32le(b, 4) & 7, [time(16), time(12), time(8)]))
}

const LOG: Admin = Admin { opcode: 0x02, nsid: u32::MAX, cdw10: 0x81 | 127 << 16, cdw11: 0 };
const WAIT: u32 = 10;
/// The system waits this long for a format. Disks without crypto need some minutes for each TB.
const FORMAT_WAIT: u32 = 4 * 3600;

// ---- ATA --------------------------------------------------------------------------------------------------------------------------

/// The user password during the erase. The erase removes it. After a loss of power the disk still has it, so a person must be able to know it.
pub const PASSWORD: &str = "ConquerorErase";

/// The Security feature set in the words 82, 85, 89, 90 and 128 of IDENTIFY DEVICE.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Security {
    pub supported: bool,
    pub enabled: bool,
    pub locked: bool,
    pub frozen: bool,
    pub expired: bool,
    pub enhanced: bool,
    /// Minutes of the normal and of the enhanced erase. None: the disk does not tell.
    pub minutes: [Option<u32>; 2],
    /// The time is longer than the value.
    pub longer: [bool; 2],
}

pub fn security(id: &[u8]) -> Security {
    let s = word(id, 128);
    let bit = |n: u32| s & 1 << n != 0;
    let time = |w: u16| {
        // bit 15: the long form, with 15 bits in place of 8
        let (v, most) = if w & 0x8000 != 0 { (w & 0x7FFF, 0x7FFF) } else { (w & 0xFF, 0xFF) };
        (Some(u32::from(v) * 2).filter(|v| *v > 0), v == most)
    };
    let (normal, enhanced) = (time(word(id, 89)), time(word(id, 90)));
    Security {
        supported: bit(0) && word(id, 82) & 2 != 0,
        enabled: bit(1) || word(id, 85) & 2 != 0,
        locked: bit(2),
        frozen: bit(3),
        expired: bit(4),
        enhanced: bit(5),
        minutes: [normal.0, enhanced.0],
        longer: [normal.1, enhanced.1],
    }
}

/// How long the system waits for the erase: twice the time that the disk tells, and 10 minutes more.
fn ata_wait(s: &Security, enhanced: bool) -> u32 {
    let i = usize::from(enhanced);
    let wait = match s.minutes[i] {
        None => 12 * 3600,
        Some(m) if s.longer[i] => (m * 120).max(48 * 3600),
        Some(m) => m * 120 + 600,
    };
    // the system counts milliseconds in 32 bits
    wait.min(30 * 86400)
}

pub const SET_PASSWORD: u8 = 0xF1;
pub const UNLOCK: u8 = 0xF2;
pub const ERASE_PREPARE: u8 = 0xF3;
pub const ERASE_UNIT: u8 = 0xF4;
pub const DISABLE_PASSWORD: u8 = 0xF6;

/// The 512 bytes of a security command with the user password. The master password can still unlock the disk (level "high").
pub fn password_block(enhanced: bool) -> [u8; 512] {
    let mut b = [0; 512];
    b[0] = if enhanced { 2 } else { 0 };
    b[2..2 + PASSWORD.len()].copy_from_slice(PASSWORD.as_bytes());
    b
}

/// A security command inside ATA PASS-THROUGH (16). `data`: it takes one block of 512 bytes.
pub fn security_cdb(command: u8, data: bool) -> [u8; 16] {
    let mut c = sat16(&Ata { command, count: u16::from(data), ..Default::default() }, false);
    if data {
        c[1] = 5 << 1; // PIO data-out
        c[2] = 0x26; // the registers come back, to the disk, in blocks, the count tells the length
    }
    c
}

/// Sends one ATA command. An error that is only in the registers is an error too.
fn ata_send(port: &dyn Port, command: u8, data: Option<&[u8; 512]>, seconds: u32) -> io::Result<()> {
    let r = port.send(&security_cdb(command, data.is_some()), data.map_or(Data::None, |d| Data::Out(d)), seconds)?;
    let bad = |s: String| Err(io::Error::other(s));
    if let Some(regs) = sat_registers(&r.sense) {
        // ERR and DF
        if regs.status & 0x21 != 0 {
            return bad(format!("The disk refused the command {command:02X}h (status {:02X}h, error {:02X}h).", regs.status, regs.error));
        }
    }
    if r.status == 0 || r.status == 2 && matches!(bridge::sense_code(&r.sense).0, 0 | 1) {
        return Ok(());
    }
    let (key, asc, ascq) = bridge::sense_code(&r.sense);
    bad(format!("The disk refused the command {command:02X}h (sense {key:X}/{asc:02X}/{ascq:02X})."))
}

fn ata_identify(port: &dyn Port) -> io::Result<Vec<u8>> {
    let mut b = vec![0; 512];
    let cdb = sat16(&Ata { command: 0xEC, count: 1, ..Default::default() }, true);
    bridge::good(port, &cdb, Data::In(&mut b), WAIT)?;
    if ata::identify(&b).is_none() || b[510] == 0xA5 && !ata::sum_ok(&b) {
        return Err(io::Error::other("The disk gives no valid ATA identity."));
    }
    Ok(b)
}

// ---- The plan ---------------------------------------------------------------------------------------------------------------------

enum Unit {
    Nvme { port: Box<dyn NvmePort>, control: Controller, ns: Vec<u8>, nsid: u32, alone: bool, log: Option<(Sanitize, u32, [Option<u32>; 3])> },
    Ata { port: Box<dyn Port>, state: Security },
}

/// Asks the disk what it can do, and proves that it is the disk of the request. It only reads.
fn unit(sys: &dyn Sys, d: &DiskReq, f: &Facts) -> Result<Unit, String> {
    let known = |serial: &str| match !serial.is_empty() && f.serials.iter().any(|s| s.trim() == serial) {
        true => Ok(()),
        false => Err("The disk that answers has another serial number.".to_string()),
    };
    let say = |e: io::Error| format!("The disk doesn't answer: {e}");
    match sys.commands(&d.path).map_err(|e| e.text)? {
        Wire::Nvme(port) => {
            let mut b = vec![0; 4096];
            port.admin(&Admin { opcode: 6, cdw10: 1, ..Default::default() }, &mut b, WAIT).map_err(say)?;
            let control = controller(&b).ok_or("The disk gives no valid NVMe identity.")?;
            known(&control.serial)?;
            let nsid = port.nsid().map_err(say)?;
            let mut ns = vec![0; 4096];
            port.admin(&Admin { opcode: 6, nsid, ..Default::default() }, &mut ns, WAIT).map_err(say)?;
            // the list of namespaces came with NVMe 1.1
            let mut list = vec![0; 4096];
            let alone = match port.admin(&Admin { opcode: 6, cdw10: 2, ..Default::default() }, &mut list, WAIT) {
                Ok(()) => u32le(&list, 0) == nsid && u32le(&list, 4) == 0,
                Err(_) => control.namespaces == 1,
            };
            let mut page = vec![0; 512];
            let log = control.sanitize.contains(&true).then(|| port.admin(&LOG, &mut page, WAIT).ok().and_then(|()| sanitize_log(&page))).flatten();
            Ok(Unit::Nvme { port, control, ns, nsid, alone, log })
        }
        Wire::Ata(port) => {
            let id = ata_identify(&*port).map_err(say)?;
            known(&ata::identify(&id).unwrap_or_default().serial)?;
            Ok(Unit::Ata { port, state: security(&id) })
        }
    }
}

impl Unit {
    /// The seconds that the disk tells for this method, or why it does not run now.
    fn able(&self, m: Method) -> Result<Option<u32>, (&'static str, String)> {
        let method = |t: &str| Err(("method", t.to_string()));
        match self {
            Unit::Nvme { control, ns, nsid, alone, log, .. } => {
                let state = log.map(|l| l.0);
                if matches!(state, Some(Sanitize::Runs(_))) {
                    return method("A sanitize command is still in work on the disk. Wait for its end.");
                }
                let time = match m {
                    FormatUser | FormatCrypto => {
                        if !control.format || m == FormatCrypto && !control.crypto {
                            return method(if m == FormatCrypto { "The disk has no format with an erase of its key." } else { "The disk has no format command." });
                        }
                        if state == Some(Sanitize::Failed) {
                            return method("The last sanitize command failed, so the disk takes no format now.");
                        }
                        if format_command(ns, *nsid, false).is_none() {
                            return method("The disk doesn't tell its format.");
                        }
                        if !alone && control.format_all {
                            return Err(("namespaces", "The command also erases other namespaces of this disk.".into()));
                        }
                        None
                    }
                    SanitizeBlock | SanitizeCrypto | SanitizeOverwrite => {
                        let i = match m {
                            SanitizeCrypto => CRYPTO,
                            SanitizeBlock => BLOCK,
                            _ => OVERWRITE,
                        };
                        if !control.sanitize[i] {
                            return method(["The disk can't sanitize with its key.", "The disk can't sanitize its blocks.", "The disk can't sanitize with an overwrite."][i]);
                        }
                        // without its log nobody knows the end of the work
                        let Some(log) = log else { return method("The disk gives no sanitize log.") };
                        if !alone {
                            return Err(("namespaces", "The command also erases other namespaces of this disk.".into()));
                        }
                        log.2[i]
                    }
                    _ => return method("This is an NVMe disk."),
                };
                Ok(time)
            }
            Unit::Ata { state: s, .. } => {
                if !matches!(m, AtaSecure | AtaEnhanced) {
                    return method("This is an ATA disk.");
                }
                let enhanced = m == AtaEnhanced;
                match () {
                    () if !s.supported => method("The disk has no erase command."),
                    () if s.locked => method("The disk is locked with a password."),
                    () if s.enabled => method("The disk already has a password."),
                    () if s.expired => method("The disk had too many wrong passwords. Switch it off and on."),
                    () if s.frozen => method("The disk is frozen: put the PC to sleep and wake it."),
                    () if enhanced && !s.enhanced => method("The disk has no enhanced erase."),
                    () => Ok(s.minutes[usize::from(enhanced)].map(|m| m * 60)),
                }
            }
        }
    }

    /// The method that runs. "auto" takes the first one that works.
    fn choose(&self, asked: Method) -> Result<(Method, Option<u32>), (&'static str, String)> {
        if asked != Auto {
            return self.able(asked).map(|t| (asked, t));
        }
        let order: &[Method] = if matches!(self, Unit::Nvme { .. }) { &NVME_ORDER } else { &ATA_ORDER };
        let mut reasons: Vec<String> = Vec::new();
        for m in order {
            match self.able(*m) {
                Ok(t) => return Ok((*m, t)),
                Err((_, why)) if !reasons.contains(&why) => reasons.push(why),
                Err(_) => {}
            }
        }
        Err(("method", reasons.join(" ")))
    }
}

/// What the operation writes. A command writes nothing itself, but the disk loses all of its data.
pub fn make(dev: &dyn Dev, p: &Purge) -> Result<Made, Stop> {
    let size = super::layout::disk_size(dev)?;
    if !p.key() {
        let mut made = Made { locks: vec![(0, size)], zone: vec![(0, size)], ..Default::default() };
        made.steps = vec![("command", 0, 0, size), ("check", 0, 0, 0)];
        made.stages.push(Stage::of(vec![Put::zeros((0, size))]));
        made.info = json!({"bytes": size});
        return Ok(made);
    }
    // a volume can also be on a disk without a table
    let whole = p.number == 0 && p.start == Some(0) && crate::table::read(dev).style == crate::table::Style::None;
    let found = if whole { None } else { super::change::understood(dev)?.partitions(dev).into_iter().find(|x| x.n == p.number) };
    let (start, length, n) = match found {
        _ if whole => (0, size, 0),
        Some(x) => (x.start, x.length, x.n),
        None => return no("number", format!("The disk has no partition {}.", p.number), ""),
    };
    if start.checked_add(length).is_none_or(|e| e > size) {
        return no("number", "The partition ends after the end of the disk.", "Repair the table first.");
    }
    let part = Part { dev, start, length };
    let key = match if p.method == Luks { keys::luks(&part) } else { keys::bitlocker(&part) } {
        Ok(k) => k,
        Err(e) => return no("method", e, "Erase the full partition instead."),
    };
    let ranges: Vec<(u64, u64)> = key.ranges.iter().map(|r| (start + r.0, r.1)).collect();
    let mut made = Made { method: p.method.name(), first: ranges.clone(), zone: ranges.clone(), locks: vec![(start, length)], ..Default::default() };
    made.steps = ranges.iter().map(|r| ("key", n, r.0, r.1)).collect();
    made.steps.push(("check", n, 0, 0));
    made.parts.push(Out1 { number: n, start, length, ..Default::default() });
    made.info = json!({"bytes": ranges.iter().map(|r| r.1).sum::<u64>(), "level": "key", "volume": key.text});
    made.notes.push(("key", format!("This destroys the {} keys on this disk. The encrypted data stays. A copy of the key data on another disk still opens it.", key.text)));
    if p.method == BitLocker {
        made.notes.push(("plain", "Space that was free before the encryption can have old data without encryption.".into()));
    }
    made.stages.push(Stage::of(ranges.into_iter().map(Put::zeros).collect()));
    Ok(made)
}

/// What a certificate can say after this method, from NIST SP 800-88 Rev. 1, tables A-5 to A-8: for ATA only the enhanced erase of a hard disk is
/// a purge. The normal erase, and both kinds on an SSD, are a clear.
fn level(m: Method, f: &Facts) -> &'static str {
    match m {
        BitLocker | Luks => "key",
        AtaSecure => "clear",
        AtaEnhanced if f.solid != Some(false) => "clear",
        _ => "purge",
    }
}

/// The checks that ask the disk. They choose the method.
pub fn checks(sys: &dyn Sys, d: &DiskReq, f: &Facts, dev: &Arc<dyn Dev>, p: &Purge, made: &mut Made) -> Result<Vec<Check>, Fail> {
    if p.key() {
        return Ok(Vec::new());
    }
    let mut out: Vec<Check> = erase::pool(dev, None).into_iter().collect();
    let mut check = |id, status, detail: String, fix: &str| out.push(Check { id, status, detail, fix: fix.into() });
    match unit(sys, d, f).map_err(|e| ("method", e)).and_then(|u| u.choose(p.method)) {
        Err((id, why)) => {
            let fix = if cfg!(target_os = "linux") { "Overwrite the disk instead." } else { "Start the PC from the rescue stick of Conqueror and erase the disk there." };
            check(id, "fail", why, fix);
        }
        Ok((m, seconds)) => {
            made.method = m.name();
            made.info = with(&made.info, json!({"level": level(m, f), "seconds": seconds}));
            check("stop", "warn", "Nobody can stop the command after its start.".into(), "");
            if matches!(m, AtaSecure | AtaEnhanced) {
                check("power", "warn", format!("If the power fails during the erase, the disk stays locked with the password {PASSWORD}. A tool such as hdparm can remove it."), "Use a power supply that is safe, and don't switch the PC off.");
            } else if m.sanitize() {
                check("power", "warn", "After a loss of power the disk continues by itself when it has power again.".into(), "");
            } else {
                check("power", "warn", "Don't switch the PC off during the erase.".into(), "");
            }
        }
    }
    Ok(out)
}

// ---- The run ----------------------------------------------------------------------------------------------------------------------

/// The places that are read before and after: two in each of 1000 equal parts, and both ends.
const PLACES: u64 = 1000;

struct Samples {
    /// (place, bytes before). Only places that had data: a place with one byte value everywhere proves nothing.
    list: Vec<(u64, Vec<u8>)>,
    count: u64,
}

fn flat(b: &[u8]) -> bool {
    b.iter().all(|c| *c == b[0])
}

fn places(size: u64, unit: u64, sys: &dyn Sys) -> Result<Vec<u64>, Fail> {
    let units = size / unit;
    let part = units / PLACES;
    if part < 4 {
        return Ok((0..units).map(|i| i * unit).collect());
    }
    let mut raw = vec![0; PLACES as usize * 16];
    sys.random(&mut raw)?;
    let mut list = vec![0, (units - 1) * unit];
    for (i, r) in raw.as_chunks::<8>().0.iter().enumerate() {
        // two halves, so the places are not the same
        let half = part / 2;
        list.push((i as u64 / 2 * part + i as u64 % 2 * half + u64::from_le_bytes(*r) % half) * unit);
    }
    list.sort_unstable();
    list.dedup();
    Ok(list)
}

/// Reads the samples. When no place has data, the disk first gets data there: without it the check after the command proves nothing.
fn before(w: &mut Work, size: u64) -> Result<Samples, Fail> {
    let unit = u64::from(w.fence.sector()).max(4096);
    let all = places(size, unit, w.sys)?;
    let mut list = Vec::new();
    w.phase("before", 0, all.len() as u64);
    for (i, at) in all.iter().enumerate() {
        w.control.go()?;
        let mut b = crate::dev::Aligned::new(unit as usize);
        if w.try_read(*at, &mut b)? && !flat(&b) {
            list.push((*at, b.to_vec()));
        }
        w.at(i as u64 + 1);
    }
    if list.is_empty() {
        w.control.go()?;
        for at in &all {
            let mut b = crate::dev::Aligned::new(unit as usize);
            w.sys.random(&mut b)?;
            w.fence.write(*at, &b)?;
            w.report.written += unit;
            list.push((*at, b.to_vec()));
        }
        w.fence.flush()?;
        for (at, want) in &list {
            if w.fence.read(*at, want.len())?[..] != want[..] {
                return Err(Fail::new("verify", "The disk doesn't keep what Conqueror writes."));
            }
        }
    }
    Ok(Samples { list, count: all.len() as u64 })
}

/// Reads the samples again. The same bytes as before are old data.
fn after(w: &mut Work, s: &Samples) -> Result<(), Fail> {
    w.phase("check", 1, s.list.len() as u64);
    for (i, (at, old)) in s.list.iter().enumerate() {
        w.control.go()?;
        let mut b = crate::dev::Aligned::new(old.len());
        if !w.try_read(*at, &mut b)? {
            w.bad("read", *at, old.len() as u64);
        } else if b[..] == old[..] {
            w.bad("data", *at, old.len() as u64);
        }
        w.at(i as u64 + 1);
    }
    w.report.samples = s.count;
    w.report.checked = w.report.bad_count == 0;
    Ok(())
}

/// Tells once each second that a command is in work, with the share of the time that the disk told.
fn ticking<R>(w: &Work, seconds: Option<u32>, f: impl FnOnce() -> R) -> R {
    struct End<'a>(&'a AtomicBool, std::thread::Thread);
    impl Drop for End<'_> {
        fn drop(&mut self) {
            self.0.store(true, Ordering::Release);
            self.1.unpark();
        }
    }
    let end = AtomicBool::new(false);
    let (out, index) = (w.out, w.index);
    std::thread::scope(|s| {
        let end = &end;
        let t = s.spawn(move || {
            let start = Instant::now();
            while !end.load(Ordering::Acquire) {
                let gone = start.elapsed().as_secs();
                let share = seconds.filter(|s| *s > 0).map_or(0, |s| (gone * 1000 / u64::from(s)).min(990));
                command_event(out, index, share, if seconds.is_some() { 1000 } else { 0 }, gone);
                std::thread::park_timeout(Duration::from_secs(1));
            }
        });
        let _end = End(end, t.thread().clone());
        f()
    })
}
fn command_event(out: &crate::job::Out, index: usize, done: u64, total: u64, seconds: u64) {
    event(out, "progress", json!({"phase": "command", "target": index, "pass": 1, "passes": 1, "done": done, "total": total, "rate": 0, "bad": 0, "seconds": seconds}));
}

fn key(w: &mut Work, p: &Purge, made: &Made) -> Result<(), Fail> {
    let Some((last, rest)) = made.first.split_last() else { return Err(Fail::new("engine", "The volume has no key ranges.")) };
    let spaces = [Space::new(rest), Space::new(&[*last])];
    let total: u64 = spaces.iter().map(|s| s.total).sum();
    w.report.total = total;
    w.control.go()?;
    for n in 1..=p.passes {
        for s in &spaces {
            w.phase("key", n, s.total);
            w.pass(s, &Pattern::Zeros, &[])?;
        }
    }
    w.report.erased = if w.report.bad_count == 0 { total } else { w.report.erased };
    for s in &spaces {
        w.phase("check", p.passes, s.total);
        w.check(s, &[(0, s.total)], &Pattern::Zeros, &[])?;
    }
    w.report.checked = w.report.bad_count == 0;
    w.reread();
    Ok(())
}

/// Sends the method that the plan chose, waits for its end and looks for old data.
pub fn run(w: &mut Work, d: &DiskReq, f: &Facts, p: &Purge, made: &Made) -> Result<(), Fail> {
    let m = Method::of(w.report.method).unwrap_or(p.method);
    if p.key() {
        key(w, p, made)?;
        w.report.level = w.report.checked.then_some("key");
        return Ok(());
    }
    let size = made.ranges().first().map_or(0, |r| r.1);
    w.report.total = size;
    let lost = |e: String| Fail::new("method", e);
    // the state again: the PC can have slept since the plan
    let unit = unit(w.sys, d, f).map_err(lost)?;
    let seconds = unit.able(m).map_err(|e| lost(e.1))?;
    let samples = before(w, size)?;
    w.control.go()?;
    w.phase("command", 1, 0);
    // from here the result is never "nothing happened"
    w.report.more = json!({"command": m.name(), "samples_data": samples.list.len(), "completed": false});
    match &unit {
        Unit::Nvme { port, .. } if m.sanitize() => sanitize(w, &**port, m)?,
        Unit::Nvme { port, ns, nsid, .. } => {
            let c = format_command(ns, *nsid, m == FormatCrypto).ok_or_else(|| lost("The disk doesn't tell its format.".into()))?;
            ticking(w, None, || port.admin(&c, &mut [], FORMAT_WAIT)).map_err(|e| lost(format!("The format failed: {e}")))?;
        }
        Unit::Ata { port, state } => ata_erase(w, &**port, state, m == AtaEnhanced, seconds)?,
    }
    w.report.more["completed"] = json!(true);
    // the system must not answer from its own memory
    w.fence.flush()?;
    after(w, &samples)?;
    w.reread();
    if w.report.checked {
        w.report.erased = size;
        w.report.level = Some(level(m, f));
    }
    Ok(())
}

fn sanitize(w: &mut Work, port: &dyn NvmePort, m: Method) -> Result<(), Fail> {
    let fail = |t: String| Fail::new("method", t);
    let c = sanitize_command(m).ok_or_else(|| fail("This is not a sanitize command.".into()))?;
    port.admin(&c, &mut [], 60).map_err(|e| fail(format!("The disk refused the sanitize command: {e}")))?;
    let start = Instant::now();
    let mut errors = 0;
    loop {
        let mut b = vec![0; 512];
        let state = port.admin(&LOG, &mut b, WAIT).ok().and_then(|()| sanitize_log(&b));
        match state {
            // the log can still have the end of an earlier command: the action must be the one of this command
            Some((Sanitize::Done, action, _)) if action == c.cdw10 & 7 => return Ok(()),
            Some((Sanitize::Failed, ..)) => return Err(fail("The sanitize command failed. The disk takes no data until another sanitize is successful.".into())),
            Some((Sanitize::Runs(n), ..)) => {
                errors = 0;
                command_event(w.out, w.index, u64::from(n), 65536, start.elapsed().as_secs());
            }
            _ => {
                errors += 1;
                if errors > 30 {
                    return Err(fail("The disk doesn't tell the state of the sanitize command.".into()));
                }
            }
        }
        // the disk does not stop: only this program does
        if w.control.stop.load(Ordering::Relaxed) {
            w.report.more["continues"] = json!(true);
            return Err(Fail::stopped());
        }
        std::thread::sleep(Duration::from_millis(if cfg!(feature = "devtools") { 20 } else { 1000 }));
    }
}

/// Makes sure that the disk has no password of this program. The result: the state of the disk has no password.
fn password_off(port: &dyn Port) -> io::Result<()> {
    let block = password_block(false);
    let mut last = io::Error::other("The disk doesn't answer.");
    for n in 0..5 {
        if n > 0 {
            std::thread::sleep(Duration::from_millis(if cfg!(feature = "devtools") { 1 } else { 2000 }));
        }
        let s = match ata_identify(port) {
            Ok(id) => security(&id),
            Err(e) => {
                last = e;
                continue;
            }
        };
        if !s.enabled && !s.locked {
            return Ok(());
        }
        if s.locked {
            if let Err(e) = ata_send(port, UNLOCK, Some(&block), WAIT) {
                last = e;
                // five wrong tries lock the disk until its power goes off and on
                if n >= 2 {
                    break;
                }
                continue;
            }
        }
        last = match ata_send(port, DISABLE_PASSWORD, Some(&block), WAIT) {
            Ok(()) => io::Error::other("The disk keeps its password."),
            Err(e) => e,
        };
    }
    Err(last)
}

fn ata_erase(w: &mut Work, port: &dyn Port, state: &Security, enhanced: bool, seconds: Option<u32>) -> Result<(), Fail> {
    let work = || -> io::Result<()> {
        ata_send(port, SET_PASSWORD, Some(&password_block(false)), WAIT)?;
        let s = security(&ata_identify(port)?);
        if !s.enabled || s.locked || s.frozen {
            return Err(io::Error::other("The disk didn't take the password for the erase."));
        }
        ata_send(port, ERASE_PREPARE, None, WAIT)?;
        ticking(w, seconds, || ata_send(port, ERASE_UNIT, Some(&password_block(enhanced)), ata_wait(state, enhanced)))
    };
    let result = work();
    let off = password_off(port);
    if let Err(e) = &off {
        w.report.more["password"] = json!(PASSWORD);
        let first = result.as_ref().err().map(|r| format!("{r} ")).unwrap_or_default();
        return Err(Fail::new("password", format!("{first}The disk still has the password {PASSWORD}: {e} Switch the disk off and on, then remove the password with a tool such as hdparm.")));
    }
    result.map_err(|e| Fail::new("method", format!("The erase failed: {e}")))
}
