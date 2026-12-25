//! ConquerorDiskWrite: `purge` with NVMe and ATA disks that a program plays, and with BitLocker and LUKS headers in memory.
#![cfg(feature = "write")]
mod common;
mod write_common;

use std::io;
use std::sync::{Arc, Mutex};

use common::put;
use conqueror_disk::dev::MemDev;
use conqueror_disk::smart::bridge::{Data, Port, Reply};
use conqueror_disk::write::keys;
use conqueror_disk::write::purge::{self, Admin, Method, NvmePort, Sanitize, Wire, PASSWORD};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use write_common::*;

fn request(f: &Fake, mut r: Value) -> Value {
    r["op"] = json!("purge");
    r["targets"] = json!([f.request_disk("disk")]);
    r
}
fn plan(f: &Fake, method: &str) -> Value {
    f.plan(request(f, json!({"method": method})))
}
fn run(f: &Fake, method: &str) -> Value {
    f.apply(request(f, json!({"method": method})))
}
fn refused(p: &Value) -> Vec<(String, String)> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| (c["id"].as_str().unwrap().into(), c["detail"].as_str().unwrap().into())).collect()
}
fn disk_data() -> Vec<u8> {
    let table = gpt_disk(16, 512, &[(1, 14, b"data")]);
    let mut d = dirt(16 * MIB);
    d[..34 * 512].copy_from_slice(&table[..34 * 512]);
    let end = d.len() - 33 * 512;
    d[end..].copy_from_slice(&table[end..]);
    d
}

// ---- NVMe

#[derive(Default)]
struct Nv {
    controller: Vec<u8>,
    ns: Vec<u8>,
    list: Vec<u32>,
    /// (SSTAT, action)
    log: (u8, u8),
    /// The number of polls until a sanitize is done.
    polls: u32,
    keeps: bool,
    fails: bool,
    refuses: bool,
    /// A person stops the job while the disk works.
    stops: bool,
    seen: Vec<Admin>,
}
struct NvPort {
    fake: Fake,
    state: Arc<Mutex<Nv>>,
}
impl NvPort {
    fn wipe(&self, crypto: bool) {
        let disk = self.fake.disk("disk");
        let mut d = disk.lock().unwrap();
        let n = d.data.len();
        // after the end of the key, the old bytes give other bytes
        d.data = if crypto { common::content(4711, n) } else { vec![0; n] };
    }
}
impl NvmePort for NvPort {
    fn nsid(&self) -> io::Result<u32> {
        Ok(1)
    }
    fn admin(&self, c: &Admin, data: &mut [u8], seconds: u32) -> io::Result<()> {
        assert!(seconds > 0);
        let mut s = self.state.lock().unwrap();
        s.seen.push(*c);
        match c.opcode {
            0x06 => match c.cdw10 {
                0 => data.copy_from_slice(&s.ns),
                1 => data.copy_from_slice(&s.controller),
                2 => s.list.iter().enumerate().for_each(|(i, n)| data[i * 4..i * 4 + 4].copy_from_slice(&n.to_le_bytes())),
                _ => panic!("{c:?}"),
            },
            0x02 => {
                assert_eq!((c.cdw10, c.nsid, data.len()), (0x7F_0081, u32::MAX, 512));
                if s.log.0 == 2 {
                    if s.stops {
                        self.fake.control.stop.store(true, std::sync::atomic::Ordering::Relaxed);
                    }
                    s.polls -= 1;
                    if s.polls == 0 {
                        s.log.0 = if s.fails { 3 } else { 1 };
                        if !s.keeps && !s.fails {
                            self.wipe(s.log.1 == 4);
                        }
                    }
                }
                data[0] = 0x34;
                data[1] = 0x12;
                data[2] = s.log.0;
                data[4] = s.log.1;
                data[8..20].fill(0xFF);
                data[12] = 90;
                data[13..16].fill(0);
            }
            0x80 | 0x84 if s.refuses => return Err(io::Error::other("The disk answered with NVMe status 0x2001.")),
            0x80 => {
                if !s.keeps {
                    self.wipe(c.cdw10 >> 9 & 7 == 2);
                }
            }
            0x84 => {
                s.log = (2, (c.cdw10 & 7) as u8);
                s.polls = 4;
            }
            _ => panic!("a command that nobody asked for: {c:?}"),
        }
        Ok(())
    }
}
fn controller(oacs: u8, fna: u8, sanicap: u8) -> Vec<u8> {
    let mut b = vec![0; 4096];
    b[4..24].copy_from_slice(b"disk                ");
    b[256] = oacs;
    b[516] = 1;
    b[524] = fna;
    b[328] = sanicap;
    b
}
fn nvme(oacs: u8, fna: u8, sanicap: u8) -> (Fake, Arc<Mutex<Nv>>) {
    let f = Fake::default();
    f.add("disk", disk_data(), 512);
    let mut ns = vec![0; 4096];
    ns[25] = 1;
    ns[26] = 1;
    let state = Arc::new(Mutex::new(Nv { controller: controller(oacs, fna, sanicap), ns, list: vec![1], ..Default::default() }));
    let (fake, s) = (f.clone(), state.clone());
    f.wires.lock().unwrap().insert("disk".into(), Box::new(move || Wire::Nvme(Box::new(NvPort { fake: fake.clone(), state: s.clone() }))));
    (f, state)
}
/// The commands that change the disk.
fn sent(s: &Arc<Mutex<Nv>>) -> Vec<Admin> {
    s.lock().unwrap().seen.iter().filter(|c| c.opcode >= 0x80).copied().collect()
}

#[test]
fn nvme_commands() {
    let mut ns = vec![0; 4096];
    ns[25] = 2;
    ns[26] = 2;
    assert_eq!(purge::format_command(&ns, 1, false), Some(Admin { opcode: 0x80, nsid: 1, cdw10: 0x202, cdw11: 0 }));
    assert_eq!(purge::format_command(&ns, 1, true).unwrap().cdw10, 0x402);
    // metadata at the end of the data, protection type 1 in the first bytes
    ns[26] = 0x12;
    ns[29] = 0x09;
    assert_eq!(purge::format_command(&ns, 3, false).unwrap().cdw10, 2 | 1 << 4 | 1 << 5 | 1 << 8 | 1 << 9);
    // format 18: the upper bits are in another place
    ns[25] = 20;
    ns[26] = 0x22;
    ns[29] = 0;
    assert_eq!(purge::format_command(&ns, 1, false).unwrap().cdw10, 2 | 1 << 9 | 1 << 12);
    // a format that is not in the list, and "all namespaces"
    ns[25] = 5;
    assert_eq!(purge::format_command(&ns, 1, false), None);
    ns[26] = 0;
    assert_eq!(purge::format_command(&ns, u32::MAX, false), None);
    let c = |m| purge::sanitize_command(m).map(|c| (c.opcode, c.nsid, c.cdw10));
    assert_eq!(c(Method::SanitizeBlock), Some((0x84, 0, 2)));
    assert_eq!(c(Method::SanitizeCrypto), Some((0x84, 0, 4)));
    assert_eq!(c(Method::SanitizeOverwrite), Some((0x84, 0, 0x13)));
    assert_eq!(c(Method::FormatUser), None);
    let mut log = vec![0; 512];
    log[..4].copy_from_slice(&[0, 0x80, 2, 0]);
    log[4] = 2;
    log[8..12].fill(0xFF);
    log[12] = 60;
    log[16..20].fill(0xFF);
    assert_eq!(purge::sanitize_log(&log), Some((Sanitize::Runs(0x8000), 2, [None, Some(60), None])));
    log[2] = 0x0C;
    assert_eq!(purge::sanitize_log(&log).unwrap().0, Sanitize::Done);
    log[2] = 3;
    assert_eq!(purge::sanitize_log(&log).unwrap().0, Sanitize::Failed);
    assert_eq!(purge::sanitize_log(&log[..20]), None);
    let c = purge::controller(&controller(2, 4, 3)).unwrap();
    assert_eq!((c.serial.as_str(), c.format, c.format_all, c.crypto, c.sanitize), ("disk", true, false, true, [true, true, false]));
}

#[test]
fn auto_takes_the_strongest() {
    for (oacs, fna, cap, method, cdw10, opcode) in [
        (2, 4, 7, "nvme_sanitize_crypto", 4, 0x84),
        (2, 4, 6, "nvme_sanitize_block", 2, 0x84),
        (2, 4, 0, "nvme_format_crypto", 0x401, 0x80),
        (2, 0, 0, "nvme_format_user", 0x201, 0x80),
    ] {
        let (f, s) = nvme(oacs, fna, cap);
        let p = plan(&f, "auto");
        assert_eq!((p["method"].as_str(), p["asked"].as_str(), p["can_apply"].as_bool(), p["what"].as_str()), (Some(method), Some("auto"), Some(true), Some("disk")), "{p}");
        assert_eq!((p["targets"][0]["method"].as_str(), p["targets"][0]["level"].as_str()), (Some(method), Some("purge")));
        assert_ne!(p["plan"], plan(&f, method)["plan"]);
        assert!(sent(&s).is_empty(), "a plan sends no command");
        let done = run(&f, "auto");
        let t = &done["targets"][0];
        assert_eq!((done["result"].as_str(), t["method"].as_str(), t["level"].as_str(), t["checked"].as_bool(), t["completed"].as_bool()), (Some("complete"), Some(method), Some("purge"), Some(true), Some(true)), "{done}");
        assert!(t["samples"].as_u64().unwrap() > 1000 && t["samples_data"].as_u64().unwrap() > 1000, "{t}");
        assert_eq!(sent(&s), [Admin { opcode, nsid: u32::from(opcode == 0x80), cdw10, cdw11: 0 }]);
    }
    // the plan is for one method: when the disk can do another one, the plan is old
    let (f, s) = nvme(2, 4, 7);
    let p = plan(&f, "auto");
    s.lock().unwrap().controller = controller(2, 4, 0);
    let mut r = request(&f, json!({"method": "auto", "v": 1, "do": "apply"}));
    r["plan"] = p["plan"].clone();
    assert_eq!(f.run(&r).pop().unwrap()["code"], "changed");
    assert!(sent(&s).is_empty());
}

#[test]
fn nvme_refusals() {
    let (f, _) = nvme(0, 0, 0);
    assert_eq!(refused(&plan(&f, "auto")), [("method".to_string(), "The disk can't sanitize with its key. The disk can't sanitize its blocks. The disk has no format with an erase of its key. The disk has no format command.".to_string())]);
    assert!(plan(&f, "auto")["method"].is_null());
    // a second namespace
    let (f, s) = nvme(2, 5, 7);
    s.lock().unwrap().list = vec![1, 2];
    assert_eq!(refused(&plan(&f, "nvme_sanitize_block"))[0].0, "namespaces");
    assert_eq!(refused(&plan(&f, "nvme_format_user"))[0].0, "namespaces");
    assert_eq!(refused(&plan(&f, "auto")).len(), 1);
    // a format that goes to one namespace works
    let (f, s) = nvme(2, 4, 0);
    s.lock().unwrap().list = vec![1, 2];
    assert_eq!(run(&f, "auto")["result"], "complete");
    // a sanitize is in work, or the last one failed
    let (f, s) = nvme(2, 4, 7);
    (s.lock().unwrap().log, s.lock().unwrap().polls) = ((2, 2), 99);
    assert_eq!(refused(&plan(&f, "auto"))[0].0, "method");
    let (f, s) = nvme(2, 4, 7);
    s.lock().unwrap().log = (3, 2);
    assert_eq!(refused(&plan(&f, "nvme_format_user"))[0].0, "method");
    assert_eq!(plan(&f, "auto")["method"], "nvme_sanitize_crypto");
    // the disk behind the path is another one
    let (f, s) = nvme(2, 4, 7);
    s.lock().unwrap().controller[4..8].copy_from_slice(b"else");
    assert_eq!(refused(&plan(&f, "auto")), [("method".to_string(), "The disk that answers has another serial number.".to_string())]);
    // an ATA command, and a system without a path for commands (Windows)
    let (f, _) = nvme(2, 4, 7);
    assert_eq!(refused(&plan(&f, "ata_secure"))[0].0, "method");
    let f = Fake::default();
    f.add("disk", disk_data(), 512);
    let p = plan(&f, "auto");
    assert_eq!(refused(&p), [("method".to_string(), "no commands here".to_string())]);
    if cfg!(windows) {
        assert!(p["checks"][0]["fix"].as_str().unwrap().contains("rescue stick"), "{p}");
    }
    let (f, s) = nvme(2, 4, 7);
    f.disk("disk").lock().unwrap().facts.system = true;
    assert_eq!(refused(&plan(&f, "auto"))[0].0, "system_disk");
    assert!(sent(&s).is_empty());
}

#[test]
fn a_command_that_lies_or_fails() {
    for method in ["nvme_sanitize_block", "nvme_format_user"] {
        let (f, s) = nvme(2, 4, 7);
        s.lock().unwrap().keeps = true;
        let done = run(&f, method);
        let t = &done["targets"][0];
        assert_eq!((done["result"].as_str(), t["level"].is_null(), t["checked"].as_bool(), t["bad"][0]["kind"].as_str()), (Some("not_complete"), true, Some(false), Some("data")), "{method}");
        assert_eq!(t["bad_count"].as_u64().unwrap().min(100), 100);
        assert!(done.to_string().len() < 100_000);
        let (f, s) = nvme(2, 4, 7);
        s.lock().unwrap().refuses = true;
        let done = run(&f, method);
        assert_eq!((done["result"].as_str(), done["targets"][0]["failed"]["code"].as_str(), done["targets"][0]["completed"].as_bool()), (Some("not_complete"), Some("method"), Some(false)), "{done}");
        assert_eq!(f.data("disk"), disk_data());
    }
    let (f, s) = nvme(2, 4, 7);
    s.lock().unwrap().fails = true;
    let done = run(&f, "auto");
    assert!(done["targets"][0]["failed"]["message"].as_str().unwrap().contains("until another sanitize"), "{done}");
}

/// Old data from an earlier sanitize in the log is not the end of this one.
#[test]
fn the_log_of_an_earlier_sanitize() {
    let (f, s) = nvme(2, 4, 7);
    s.lock().unwrap().log = (1, 2);
    let done = run(&f, "nvme_sanitize_crypto");
    assert_eq!(done["result"], "complete", "{done}");
}

/// A disk with no data in its samples gets data first, so the check after the command proves something.
#[test]
fn an_empty_disk_gets_marks() {
    for keeps in [false, true] {
        let (f, s) = nvme(2, 4, 7);
        {
            let d = f.disk("disk");
            let mut d = d.lock().unwrap();
            d.data = vec![0; 16 << 20];
        }
        s.lock().unwrap().keeps = keeps;
        let done = run(&f, "nvme_sanitize_block");
        assert_eq!(done["result"], if keeps { "not_complete" } else { "complete" }, "{keeps}");
        assert!(done["targets"][0]["samples_data"].as_u64().unwrap() > 1000);
    }
}

/// A stop before the command changes nothing. After it the sanitize goes on without the program, and the result says it.
#[test]
fn a_stop_of_a_sanitize() {
    let (f, s) = nvme(2, 4, 7);
    f.faults.lock().unwrap().stop_at = Some(1);
    assert_eq!(run(&f, "nvme_sanitize_block")["event"], "stopped");
    assert!(sent(&s).is_empty() && f.data("disk") == disk_data());
    let (f, s) = nvme(2, 4, 7);
    s.lock().unwrap().stops = true;
    let done = run(&f, "nvme_sanitize_block");
    let t = &done["targets"][0];
    assert_eq!((done["result"].as_str(), t["continues"].as_bool(), t["completed"].as_bool(), t["level"].is_null()), (Some("stopped"), Some(true), Some(false), true), "{done}");
}

// ---- ATA

#[derive(Default)]
struct AtaState {
    enabled: bool,
    locked: bool,
    frozen: bool,
    prepared: bool,
    enhanced: bool,
    supported: bool,
    fails: bool,
    keeps_password: bool,
    keeps: bool,
    password: Vec<u8>,
    seen: Vec<u8>,
}
struct AtaPort {
    fake: Fake,
    state: Arc<Mutex<AtaState>>,
}
fn identify(s: &AtaState) -> Vec<u8> {
    let mut b = vec![0u8; 512];
    let mut w = |n: usize, v: u16| b[n * 2..n * 2 + 2].copy_from_slice(&v.to_le_bytes());
    w(0, 0x0040);
    let serial = b"disk                ";
    for (i, p) in serial.chunks(2).enumerate() {
        w(10 + i, u16::from_be_bytes([p[0], p[1]]));
    }
    w(83, 0x4000);
    w(82, if s.supported { 2 } else { 0 });
    w(85, if s.enabled { 2 } else { 0 });
    w(89, 30);
    w(90, 0x8000 | 400);
    let bits = [s.supported, s.enabled, s.locked, s.frozen, false, s.enhanced];
    w(128, bits.iter().enumerate().map(|(i, b)| u16::from(*b) << i).sum());
    b[510] = 0xA5;
    b[511] = 0u8.wrapping_sub(b[..511].iter().fold(0u8, |a, c| a.wrapping_add(*c)));
    b
}
impl Port for AtaPort {
    fn send(&self, cdb: &[u8], data: Data, _: u32) -> io::Result<Reply> {
        let mut s = self.state.lock().unwrap();
        assert_eq!((cdb.len(), cdb[0]), (16, 0x85));
        let command = cdb[14];
        s.seen.push(command);
        // status 41h with ABRT
        let abort = || Ok(Reply { status: 2, got: 0, sense: vec![0x72, 0x0B, 0, 0, 0, 0, 0, 14, 9, 12, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x41] });
        let good = || Ok(Reply { status: 2, got: 0, sense: vec![0x72, 1, 0, 0x1D, 0, 0, 0, 14, 9, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x50] });
        let block = match &data {
            Data::Out(b) => {
                assert_eq!((cdb[1], cdb[2], cdb[6], b.len()), (5 << 1, 0x26, 1, 512));
                b.to_vec()
            }
            _ => Vec::new(),
        };
        match command {
            0xEC => {
                if let Data::In(b) = data {
                    b.copy_from_slice(&identify(&s));
                }
                return Ok(Reply { status: 0, got: 512, sense: Vec::new() });
            }
            _ if s.frozen => return abort(),
            0xF1 => {
                assert_eq!(block[..2], [0, 0]);
                s.password = block[2..34].to_vec();
                s.enabled = true;
            }
            0xF3 => s.prepared = true,
            0xF4 => {
                if !s.prepared || block[2..34] != s.password[..] {
                    return abort();
                }
                if s.fails {
                    s.locked = true;
                    return abort();
                }
                if !s.keeps {
                    let n = 16 << 20;
                    self.fake.disk("disk").lock().unwrap().data = vec![0; n];
                }
                if !s.keeps_password {
                    s.enabled = false;
                }
            }
            0xF2 | 0xF6 => {
                if block[2..34] != s.password[..] || command == 0xF6 && s.locked {
                    return abort();
                }
                s.locked = false;
                if command == 0xF6 && !s.keeps_password {
                    s.enabled = false;
                }
            }
            c => panic!("a command that nobody asked for: {c:02X}"),
        }
        good()
    }
}
fn ata(solid: bool, state: AtaState) -> (Fake, Arc<Mutex<AtaState>>) {
    let f = Fake::default();
    f.add("disk", disk_data(), 512);
    f.disk("disk").lock().unwrap().facts.solid = Some(solid);
    let state = Arc::new(Mutex::new(state));
    let (fake, s) = (f.clone(), state.clone());
    f.wires.lock().unwrap().insert("disk".into(), Box::new(move || Wire::Ata(Box::new(AtaPort { fake: fake.clone(), state: s.clone() }))));
    (f, state)
}
fn good() -> AtaState {
    AtaState { supported: true, enhanced: true, ..Default::default() }
}

#[test]
fn ata_values() {
    let s = purge::security(&identify(&AtaState { locked: true, ..good() }));
    assert_eq!((s.supported, s.enabled, s.locked, s.frozen, s.enhanced, s.minutes, s.longer), (true, false, true, false, true, [Some(60), Some(800)], [false, false]));
    let mut id = identify(&good());
    id[178..182].copy_from_slice(&[0xFF, 0, 0, 0]);
    let s = purge::security(&id);
    assert_eq!((s.minutes, s.longer), ([Some(510), None], [true, false]));
    let b = purge::password_block(true);
    assert_eq!((b[0], b[1], &b[2..16], b[16..].iter().all(|c| *c == 0)), (2, 0, PASSWORD.as_bytes(), true));
    assert_eq!(purge::security_cdb(0xF3, false), [0x85, 6, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xF3, 0]);
    assert_eq!(purge::security_cdb(0xF4, true), [0x85, 10, 0x26, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0xF4, 0]);
}

#[test]
fn an_ata_erase() {
    for (solid, state, method, level) in [
        (false, good(), "ata_enhanced", "purge"),
        (true, good(), "ata_enhanced", "clear"),
        (false, AtaState { enhanced: false, ..good() }, "ata_secure", "clear"),
    ] {
        let (f, s) = ata(solid, state);
        let p = plan(&f, "auto");
        assert_eq!((p["method"].as_str(), p["targets"][0]["level"].as_str()), (Some(method), Some(level)), "{p}");
        assert!(p["checks"].as_array().unwrap().iter().any(|c| c["id"] == "power" && c["detail"].as_str().unwrap().contains(PASSWORD)));
        assert!(s.lock().unwrap().seen.iter().all(|c| *c == 0xEC), "a plan sends no command");
        let done = run(&f, "auto");
        let t = &done["targets"][0];
        assert_eq!((done["result"].as_str(), t["level"].as_str(), t["method"].as_str()), (Some("complete"), Some(level), Some(method)), "{done}");
        let s = s.lock().unwrap();
        let seen: Vec<u8> = s.seen.iter().filter(|c| **c != 0xEC).copied().collect();
        assert_eq!(seen, [0xF1, 0xF3, 0xF4]);
        assert!(!s.enabled && !s.locked);
    }
}

/// The password is off at the end, also when the erase fails.
#[test]
fn a_failed_ata_erase_leaves_no_password() {
    let (f, s) = ata(false, AtaState { fails: true, ..good() });
    let done = run(&f, "ata_enhanced");
    assert_eq!((done["result"].as_str(), done["targets"][0]["failed"]["code"].as_str()), (Some("not_complete"), Some("method")), "{done}");
    assert!(done["targets"][0]["password"].is_null());
    {
        let s = s.lock().unwrap();
        assert!(!s.enabled && !s.locked && s.seen.ends_with(&[0xF2, 0xF6, 0xEC]), "{:?}", s.seen);
    }
    // the disk keeps it: the result tells the password
    let (f, _) = ata(false, AtaState { keeps_password: true, ..good() });
    let done = run(&f, "ata_enhanced");
    let t = &done["targets"][0];
    assert_eq!((done["result"].as_str(), t["failed"]["code"].as_str(), t["password"].as_str(), t["level"].is_null()), (Some("not_complete"), Some("password"), Some(PASSWORD), true), "{done}");
    // it says "done" and has the old data
    let (f, _) = ata(false, AtaState { keeps: true, ..good() });
    assert_eq!(run(&f, "auto")["result"], "not_complete");
}

#[test]
fn ata_refusals() {
    for (state, text) in [
        (AtaState { frozen: true, ..good() }, "The disk is frozen: put the PC to sleep and wake it."),
        (AtaState { enabled: true, ..good() }, "The disk already has a password."),
        (AtaState { enabled: true, locked: true, ..good() }, "The disk is locked with a password."),
        (AtaState::default(), "The disk has no erase command."),
    ] {
        let (f, s) = ata(false, state);
        for method in ["auto", "ata_secure"] {
            assert_eq!(refused(&plan(&f, method)), [("method".to_string(), text.to_string())]);
        }
        assert!(s.lock().unwrap().seen.iter().all(|c| *c == 0xEC));
    }
    let (f, _) = ata(false, AtaState { enhanced: false, ..good() });
    assert_eq!(refused(&plan(&f, "ata_enhanced"))[0].1, "The disk has no enhanced erase.");
}

// ---- Keys

const GUID: [u8; 16] = [0x3b, 0xd6, 0x67, 0x49, 0x29, 0x2e, 0xd8, 0x4a, 0x83, 0x99, 0xf6, 0xa3, 0x39, 0xe3, 0xd0, 0x01];
const BLOCKS: [u64; 3] = [2 * MIB, 4 * MIB, 6 * MIB];

/// A volume of 8 MiB with BitLocker. `go`: a drive for BitLocker To Go.
fn bitlocker(go: bool) -> Vec<u8> {
    let mut v = dirt(8 * MIB);
    put(&mut v, 3, if go { b"MSWIN4.1" } else { b"-FVE-FS-" });
    let at = if go { 424 } else { 160 };
    put(&mut v, at, &GUID);
    for (i, b) in BLOCKS.iter().enumerate() {
        put(&mut v, at + 16 + i * 8, &b.to_le_bytes());
        let m = *b as usize;
        put(&mut v, m, b"-FVE-FS-");
        put(&mut v, m + 8, &[0x40, 0, 2, 0, 4, 0, 4, 0]);
        for (k, o) in BLOCKS.iter().enumerate() {
            put(&mut v, m + 32 + k * 8, &o.to_le_bytes());
        }
    }
    put(&mut v, 510, &[0x55, 0xAA]);
    v
}
fn luks1() -> Vec<u8> {
    let mut v = dirt(8 * MIB);
    v[..592].fill(0);
    put(&mut v, 0, b"LUKS\xba\xbe\x00\x01aes");
    put(&mut v, 40, b"xts-plain64");
    put(&mut v, 104, &4096u32.to_be_bytes());
    put(&mut v, 108, &64u32.to_be_bytes());
    for i in 0..8 {
        put(&mut v, 208 + i * 48 + 40, &(8 + 504 * i as u32).to_be_bytes());
        put(&mut v, 208 + i * 48 + 44, &4000u32.to_be_bytes());
    }
    v
}
const JSON: &str = r#"{"keyslots":{"0":{"type":"luks2","key_size":64,"area":{"type":"raw","offset":"32768","size":"258048"}}},"tokens":{},
    "segments":{"0":{"type":"crypt","offset":"4194304","size":"dynamic","encryption":"aes-xts-plain64","sector_size":512}},"digests":{},"config":{"json_size":"12288","keyslots_size":"4161536"}}"#;
fn luks2(json: &str) -> Vec<u8> {
    let mut v = dirt(8 * MIB);
    for (at, magic) in [(0usize, b"LUKS\xba\xbe"), (0x4000, b"SKUL\xba\xbe")] {
        v[at..at + 0x4000].fill(0);
        put(&mut v, at, magic);
        put(&mut v, at + 6, &2u16.to_be_bytes());
        put(&mut v, at + 8, &0x4000u64.to_be_bytes());
        put(&mut v, at + 72, b"sha256");
        put(&mut v, at + 256, &(at as u64).to_be_bytes());
        put(&mut v, at + 4096, json.as_bytes());
        let sum = Sha256::digest(&v[at..at + 0x4000]);
        put(&mut v, at + 448, &sum);
    }
    v
}
fn on_a_disk(volume: &[u8]) -> Fake {
    let table = gpt_disk(12, 512, &[(2, 8, volume)]);
    let f = Fake::default();
    f.add("disk", table, 512);
    f
}

#[test]
fn the_places_of_the_keys() {
    let dev = |v: Vec<u8>| MemDev(v, 512);
    for go in [false, true] {
        assert_eq!(keys::bitlocker(&dev(bitlocker(go))).unwrap().ranges, [(2 * MIB, 65536), (4 * MIB, 65536), (6 * MIB, 65536), (0, 4096)]);
    }
    assert_eq!(keys::luks(&dev(luks1())).unwrap().ranges, [(4096, 2 * MIB - 4096), (0, 4096)]);
    assert_eq!(keys::luks(&dev(luks2(JSON))).unwrap().ranges, [(4096, 4 * MIB - 4096), (0, 4096)]);
    // one good copy is enough
    let mut v = bitlocker(false);
    v[2 * MIB as usize..2 * MIB as usize + 512].fill(0);
    v[4 * MIB as usize..4 * MIB as usize + 512].fill(0);
    assert!(keys::bitlocker(&dev(v.clone())).is_ok());
    v[6 * MIB as usize..6 * MIB as usize + 512].fill(0);
    assert!(keys::bitlocker(&dev(v)).is_err());
    for at in [100usize, 0x4000 + 100] {
        let mut v = luks2(JSON);
        v[at] ^= 1;
        assert!(keys::luks(&dev(v.clone())).is_ok(), "{at}");
        v[(at + 0x4000) % 0x8000] ^= 1;
        assert!(keys::luks(&dev(v)).is_err());
    }
}

/// All that is not understood is refused.
#[test]
fn strange_headers() {
    let bad = |v: Vec<u8>, what: &str| {
        let d = MemDev(v, 512);
        assert!(keys::bitlocker(&d).is_err() && keys::luks(&d).is_err(), "{what}");
    };
    let with = |mut v: Vec<u8>, at: usize, b: &[u8]| {
        put(&mut v, at, b);
        v
    };
    bad(vec![0; 8 << 20], "zeros");
    bad(dirt(8 * MIB), "other bytes");
    let b = || bitlocker(false);
    bad(with(b(), 160, &[0x3b, 0x4d, 0xa8, 0x92]), "another GUID");
    bad(with(b(), 176, &(8 * MIB).to_le_bytes()), "a block after the end");
    bad(with(b(), 176, &BLOCKS[1].to_le_bytes()), "two blocks at one place");
    bad(with(b(), 176, &(2 * MIB + 100).to_le_bytes()), "not in whole sectors");
    bad(with(b(), 4 * MIB as usize + 40, &(5 * MIB).to_le_bytes()), "a copy with another place");
    bad(with(b(), 4 * MIB as usize + 12, &[5]), "the encryption is in work");
    bad(with(b(), 4 * MIB as usize + 10, &[1]), "the kind of Windows Vista");
    bad(with(luks1(), 104, &[0, 0, 0, 0]), "a header without data");
    bad(with(luks1(), 104, &[0xFF; 4]), "data after the end");
    bad(with(luks1(), 8, b"cipher_null\0"), "no encryption");
    bad(with(luks1(), 208 + 7 * 48 + 40, &4000u32.to_be_bytes()), "a key slot in the data");
    for (from, to) in [("\"crypt\"", "\"linear\""), ("aes-xts-plain64", "cipher_null-ecb"), ("4194304", "0"), ("\"32768\"", "\"100\""), ("258048", "9258048"), ("\"json_size\"", "\"requirements\":{\"mandatory\":[\"online-reencrypt\"]},\"json_size\""), ("4194304", "9999999999")] {
        assert!(JSON.contains(from));
        bad(luks2(&JSON.replace(from, to)), to);
    }
}

#[test]
fn the_end_of_the_keys() {
    let start = 2 * MIB;
    for (method, volume, ranges) in [
        ("bitlocker_key", bitlocker(false), vec![(2 * MIB, 65536), (4 * MIB, 65536), (6 * MIB, 65536), (0, 4096)]),
        ("luks_key", luks1(), vec![(0, 2 * MIB)]),
        ("luks_key", luks2(JSON), vec![(0, 4 * MIB)]),
    ] {
        let f = on_a_disk(&volume);
        let before = f.data("disk");
        let r = |passes: u32| request(&f, json!({"method": method, "number": 1, "start": start, "passes": passes}));
        let p = f.plan(r(1));
        assert_eq!((p["what"].as_str(), p["method"].as_str(), p["verify"].as_str(), p["can_apply"].as_bool(), p["loses_data"].as_bool()), (Some("key"), Some(method), Some("full"), Some(true), Some(true)), "{p}");
        let done = f.apply(r(2));
        let t = &done["targets"][0];
        assert_eq!((done["result"].as_str(), t["level"].as_str(), t["checked"].as_bool(), t["passes"].as_u64()), (Some("complete"), Some("key"), Some(true), Some(2)), "{done}");
        let after = f.data("disk");
        for (i, (a, b)) in before.iter().zip(&after).enumerate() {
            let inside = ranges.iter().any(|r| (start + r.0..start + r.0 + r.1).contains(&(i as u64)));
            assert!(if inside { *b == 0 } else { a == b }, "{method}: byte {i}");
        }
        assert_eq!(f.disk("disk").lock().unwrap().locks, [(start, 8 * MIB)]);
        // the sector that tells the places goes last in each pass
        let writes = f.disk("disk").lock().unwrap().writes.clone();
        assert_eq!(writes.last(), Some(&(start, 4096)));
    }
    // the other kind, a stop before the first write, and a disk that ignores writes
    let f = on_a_disk(&luks1());
    let r = json!({"method": "bitlocker_key", "number": 1, "start": start});
    assert_eq!(refused(&f.plan(request(&f, r)))[0].0, "method");
    let f = on_a_disk(&bitlocker(false));
    f.disk("disk").lock().unwrap().ignores = vec![(start + 4 * MIB, 65536)];
    let done = f.apply(request(&f, json!({"method": "bitlocker_key", "number": 1, "start": start})));
    assert_eq!((done["result"].as_str(), done["targets"][0]["level"].is_null()), (Some("not_complete"), true), "{done}");
}

/// LUKS on a disk without a table.
#[test]
fn a_volume_on_the_full_disk() {
    let f = Fake::default();
    f.add("disk", luks2(JSON), 512);
    let done = f.apply(request(&f, json!({"method": "luks_key", "number": 0, "start": 0})));
    assert_eq!(done["result"], "complete", "{done}");
    assert!(f.data("disk")[..4 * MIB as usize].iter().all(|b| *b == 0));
    let f = on_a_disk(&luks1());
    assert_eq!(refused(&f.plan(request(&f, json!({"method": "luks_key", "number": 0, "start": 0}))))[0].0, "number");
}

#[test]
fn wrong_requests() {
    let (f, _) = nvme(2, 4, 7);
    for bad in [json!({}), json!({"method": "nvme"}), json!({"method": "auto", "passes": 2}), json!({"method": "auto", "number": 1, "start": 0}), json!({"method": "luks_key"}), json!({"method": "luks_key", "number": 1}), json!({"method": "auto", "verify": "none"})] {
        let p = f.plan(request(&f, bad.clone()));
        assert_eq!(p["code"], "protocol", "{bad}: {p}");
    }
}
