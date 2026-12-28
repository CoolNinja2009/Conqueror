//! The health reader: the gate, the parsers with real byte layouts, and whole operations on a disk that is not there.
use std::io;
use std::sync::{Arc, Mutex};

use conqueror_disk::smart::bridge::{sat12, sat16, sat_registers, vendor_ata, Bridge, Data, Port, Reply, Scsi};
use conqueror_disk::smart::gate::{ata_allowed, nvme_log_allowed, scsi_allowed, Ata, Gate, Regs, Wire};
use conqueror_disk::smart::health::Level;
use conqueror_disk::smart::{ata, nvme, probe, scsi, selftest_on, styles, Bus, Found, Style};

// --- blocks ----------------------------------------------------------------------------------------------------------

fn put_word(b: &mut [u8], n: usize, v: u16) {
    b[n * 2..n * 2 + 2].copy_from_slice(&v.to_le_bytes());
}
fn put_text(b: &mut [u8], first: usize, words: usize, text: &str) {
    let mut t = text.as_bytes().to_vec();
    t.resize(words * 2, b' ');
    for (i, pair) in t.chunks(2).enumerate() {
        put_word(b, first + i, u16::from_be_bytes([pair[0], pair[1]]));
    }
}
fn identify_block(rpm: u16) -> Vec<u8> {
    let mut b = vec![0u8; 512];
    put_word(&mut b, 0, 0x0040);
    put_text(&mut b, 10, 10, "W3PTLDX2");
    put_text(&mut b, 23, 4, "0001SDC1");
    put_text(&mut b, 27, 20, "ST500VT000-1DK142");
    put_word(&mut b, 76, 0b1110);
    put_word(&mut b, 77, 2 << 1); // now: 3 Gb/s
    put_word(&mut b, 82, 1 | 1 << 10);
    put_word(&mut b, 83, 0x4000 | 1 << 10 | 1 << 11);
    put_word(&mut b, 84, 0x4002);
    put_word(&mut b, 85, 1);
    put_word(&mut b, 100, 0x6DB0); // 976 776 624 sectors
    put_word(&mut b, 101, 0x3A38);
    put_word(&mut b, 217, rpm);
    b
}
fn sum(b: &mut [u8]) {
    b[511] = 0;
    let s = b[..511].iter().fold(0u8, |s, c| s.wrapping_add(*c));
    b[511] = 0u8.wrapping_sub(s);
}
/// (id, prefail, value, worst, raw)
fn smart_block(list: &[(u8, bool, u8, u8, u64)]) -> Vec<u8> {
    let mut b = vec![0u8; 512];
    for (i, (id, prefail, value, worst, raw)) in list.iter().enumerate() {
        let p = &mut b[2 + i * 12..14 + i * 12];
        p[0] = *id;
        p[1] = u8::from(*prefail);
        p[3] = *value;
        p[4] = *worst;
        p[5..11].copy_from_slice(&raw.to_le_bytes()[..6]);
    }
    b[367] = 0x10; // self-test is there
    b[372] = 2;
    b[373] = 0xFF;
    b[375..377].copy_from_slice(&300u16.to_le_bytes());
    sum(&mut b);
    b
}
fn limits_block(list: &[(u8, u8)]) -> Vec<u8> {
    let mut b = vec![0u8; 512];
    for (i, (id, limit)) in list.iter().enumerate() {
        b[2 + i * 12] = *id;
        b[3 + i * 12] = *limit;
    }
    sum(&mut b);
    b
}
const GOOD: &[(u8, bool, u8, u8, u64)] = &[
    (5, true, 100, 100, 0),
    (9, false, 90, 90, 12345),
    (12, false, 100, 100, 77),
    (194, false, 66, 48, 0x0034_0014_0022), // 34 now, 20 lowest, 52 highest
    (197, false, 100, 100, 0),
    (199, false, 200, 200, 3),
    (241, false, 99, 99, 40_000_000),
];
fn health_log() -> Vec<u8> {
    let mut b = vec![0u8; 512];
    b[1..3].copy_from_slice(&313u16.to_le_bytes()); // 40 °C
    b[3] = 100;
    b[4] = 10;
    b[5] = 8;
    b[48..56].copy_from_slice(&1000u64.to_le_bytes());
    b[128..136].copy_from_slice(&955u64.to_le_bytes());
    b
}
fn page(code: u8, params: &[(u16, &[u8])]) -> Vec<u8> {
    let mut body = Vec::new();
    for (c, d) in params {
        body.extend_from_slice(&c.to_be_bytes());
        body.extend_from_slice(&[0, d.len() as u8]);
        body.extend_from_slice(d);
    }
    let mut p = vec![code, 0];
    p.extend_from_slice(&(body.len() as u16).to_be_bytes());
    p.extend(body);
    p
}

// --- the gate --------------------------------------------------------------------------------------------------------

#[test]
fn only_reads_and_self_tests_go_to_a_disk() {
    let smart = |features, lba: u64, count| Ata { command: 0xB0, features, count, lba: 0xC24F00 | lba, device: 0 };
    let plain = |command, features, count| Ata { command, features, count, lba: 0, device: 0 };
    assert!(ata_allowed(&plain(0xEC, 0, 1), 512));
    assert!(ata_allowed(&smart(0xD0, 0, 1), 512));
    assert!(ata_allowed(&smart(0xD4, 1, 0), 0));
    assert!(ata_allowed(&smart(0xD4, 0x7F, 0), 0));
    assert!(ata_allowed(&plain(0x27, 0, 0), 0));
    assert!(ata_allowed(&plain(0xB1, 0xC2, 1), 512));
    assert!(!ata_allowed(&smart(0xD4, 0x81, 0), 0), "a captive self-test stops the disk");
    for feature in [0xD2, 0xD3, 0xD6, 0xD8, 0xD9] {
        assert!(!ata_allowed(&smart(feature, 0, 0), 0));
        assert!(!ata_allowed(&smart(feature, 0, 1), 512));
    }
    // DCO restore, DCO set, DCO freeze
    for feature in [0xC0, 0xC1, 0xC3] {
        assert!(!ata_allowed(&plain(0xB1, feature, 0), 0));
    }
    // each other command is refused: writes, erase, set max, security, trim, set features, sanitize, flush
    let known = [0xEC, 0xB0, 0x2F, 0xF8, 0x27, 0xB1, 0x40, 0x42, 0xE5];
    for command in (0..=255u8).filter(|c| !known.contains(c)) {
        for feature in [0, 1, 0xD0] {
            assert!(!ata_allowed(&plain(command, feature, 1), 512), "{command:#x}");
            assert!(!ata_allowed(&plain(command, feature, 0), 0), "{command:#x}");
        }
    }

    let sense = [0x03, 0, 0, 0, 18, 0];
    assert!(scsi_allowed(&sense));
    assert!(scsi_allowed(&[0x1D, 0x20, 0, 0, 0, 0]));
    assert!(!scsi_allowed(&[0x1D, 0xA0, 0, 0, 0, 0]), "a test in the foreground");
    assert!(!scsi_allowed(&[0x1D, 0x10, 0, 0, 8, 0]), "diagnostic parameters");
    assert!(!scsi_allowed(&[0x4D, 1, 0, 0, 0, 0, 0, 0, 8, 0]), "save parameters");
    assert!(!scsi_allowed(&[0x2F, 0x02, 0, 0, 0, 0, 0, 0, 1, 0]), "verify with data");
    assert!(!scsi_allowed(&[0x9E, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]));
    assert!(!scsi_allowed(&[]));
    // write, format, unmap, sanitize, mode select, log select, the pass-through opcodes themselves
    for op in [0x04, 0x0A, 0x15, 0x2A, 0x42, 0x48, 0x4C, 0x55, 0x85, 0x8A, 0xA1, 0xAA, 0xE4, 0xE6, 0xDF, 0x24, 0xF8] {
        for len in [6, 10, 12, 16] {
            let mut c = vec![0u8; len];
            c[0] = op;
            assert!(!scsi_allowed(&c), "{op:#x}");
        }
    }
    assert!(nvme_log_allowed(2) && nvme_log_allowed(6) && !nvme_log_allowed(0x81));
}

/// Records what reaches the disk.
#[derive(Default, Clone)]
struct Fake {
    log: Arc<Mutex<Vec<String>>>,
    identify: Vec<u8>,
    data: Vec<u8>,
    limits: Vec<u8>,
    controller: Vec<u8>,
    health: Vec<u8>,
    testlog: Vec<u8>,
    pages: Vec<Vec<u8>>,
    will_fail: bool,
    native: u64,
}
impl Fake {
    fn note(&self, s: String) {
        self.log.lock().unwrap().push(s);
    }
}
fn fill(data: &mut [u8], from: &[u8]) -> io::Result<()> {
    if from.is_empty() {
        return Err(io::ErrorKind::Unsupported.into());
    }
    let n = data.len().min(from.len());
    data[..n].copy_from_slice(&from[..n]);
    Ok(())
}
impl Wire for Fake {
    fn ata(&self, tf: &Ata, data: &mut [u8]) -> io::Result<Regs> {
        self.note(format!("ata {:02x} {:02x} {:x}", tf.command, tf.features, tf.lba));
        match (tf.command, tf.features) {
            (0xEC, _) => fill(data, &self.identify)?,
            (0xB0, 0xD0) => fill(data, &self.data)?,
            (0xB0, 0xD1) => fill(data, &self.limits)?,
            (0xB0, 0xD5) => fill(data, &self.testlog)?,
            (0xB0, 0xDA) => return Ok(Regs { lba: if self.will_fail { 0x2CF400 } else { 0xC24F00 }, ..Regs::default() }),
            (0x27, _) => return Ok(Regs { lba: self.native, ..Regs::default() }),
            _ => {}
        }
        Ok(Regs::default())
    }
    fn scsi(&self, cdb: &[u8], data: &mut [u8]) -> io::Result<usize> {
        self.note(format!("scsi {:02x} {:02x}", cdb[0], cdb[1]));
        if cdb[0] == 0x4D {
            let p = self.pages.iter().find(|p| p[0] == cdb[2] & 0x3F).ok_or(io::ErrorKind::Unsupported)?;
            fill(data, p)?;
            return Ok(p.len().min(data.len()));
        }
        Ok(data.len())
    }
    fn nvme_identify(&self, _: u32, _: u32, data: &mut [u8]) -> io::Result<()> {
        fill(data, &self.controller)
    }
    fn nvme_log(&self, page: u8, _: u32, data: &mut [u8]) -> io::Result<()> {
        fill(data, if page == 2 { &self.health } else { &self.testlog })
    }
    fn nvme_selftest(&self, _: u32, code: u8) -> io::Result<()> {
        self.note(format!("nvme selftest {code}"));
        Ok(())
    }
}

fn found(style: Style, fake: &Fake) -> Found {
    Found { tries: vec![(style, Gate::new(Box::new(fake.clone())))], ssd: None, sector: 512 }
}

#[test]
fn a_refused_command_does_not_reach_the_disk() {
    let fake = Fake::default();
    let gate = Gate::new(Box::new(fake.clone()));
    assert!(gate.ata(&Ata { command: 0x35, count: 1, ..Ata::default() }, &mut [0u8; 512]).is_err());
    assert!(gate.scsi(&[0x2A, 0, 0, 0, 0, 0, 0, 0, 1, 0], &mut [0u8; 512]).is_err());
    assert!(gate.nvme_selftest(1, 3).is_err());
    assert!(gate.nvme_log(0xC0, 0, &mut [0u8; 512]).is_err());
    assert!(gate.nvme_identify(6, 0, &mut vec![0u8; 4096]).is_err());
    assert!(gate.ata_verify(0, 0).is_err());
    assert!(gate.nvme_verify(0, 8).is_err());
    assert!(fake.log.lock().unwrap().is_empty());
    gate.ata_verify(4096, 65536).unwrap();
    gate.scsi_verify(1 << 33, 8).unwrap();
    assert_eq!(*fake.log.lock().unwrap(), ["ata 42 00 1000", "scsi 8f 00"]);
}

// --- ATA -------------------------------------------------------------------------------------------------------------

#[test]
fn identify_of_an_ata_disk() {
    let i = ata::identify(&identify_block(5400)).unwrap();
    assert_eq!((i.serial.as_str(), i.firmware.as_str(), i.model.as_str()), ("W3PTLDX2", "0001SDC1", "ST500VT000-1DK142"));
    assert_eq!((i.sectors, i.rpm), (976_776_624, Some(5400)));
    assert_eq!((i.link_now, i.link_max), (Some("SATA 3 Gb/s"), Some("SATA 6 Gb/s")));
    assert!(i.smart && i.smart_on && i.selftest && i.hpa && i.dco && i.lba48);
    assert_eq!(ata::identify(&identify_block(1)).unwrap().rpm, Some(0));
    assert_eq!(ata::identify(&[0u8; 512]), None);
    assert_eq!(ata::identify(&[0xFF; 512]), None);
    assert_eq!(ata::identify(&[1u8; 100]), None);
}

#[test]
fn smart_values_of_a_good_disk() {
    let limits = limits_block(&[(5, 36), (194, 0)]);
    let (h, rows) = ata::smart(&smart_block(GOOD), Some(&limits), Some(false), false, "ST500VT000-1DK142").unwrap();
    assert_eq!(h.level, Level::Good);
    assert_eq!((h.celsius, h.hours, h.starts, h.cable_errors), (Some(34), Some(12345), Some(77), Some(3)));
    assert_eq!((h.bad_sectors, h.bytes_written, h.wear_percent, h.life_left_percent), (Some(0), Some(40_000_000 * 512), None, None));
    let t = rows.iter().find(|r| r.n == 194).unwrap();
    assert_eq!(t.raw_text, "34 °C (lowest 20, highest 52)");
    assert_eq!(rows.iter().find(|r| r.n == 5).unwrap().limit, Some(36));
    assert_eq!(rows.iter().find(|r| r.n == 199).unwrap().state, "watch");
    assert_eq!(rows.iter().find(|r| r.n == 241).unwrap().raw_text, "20.5 GB");
}

#[test]
fn a_few_replaced_blocks_of_an_ssd_are_a_note() {
    let look = |list: &[(u8, bool, u8, u8, u64)], ssd: bool| {
        let (h, rows) = ata::smart(&smart_block(list), None, Some(false), ssd, "X").unwrap();
        (h.level, h.reason, rows[0].state)
    };
    let one = [(5, true, 100, 100, 1), (187, false, 100, 100, 0)];
    assert_eq!(look(&one, true), (Level::Good, "The disk replaced 1 weak block with spare memory. This is normal for an SSD.".into(), "ok"));
    assert_eq!(look(&one, false), (Level::Watch, "The disk replaced 1 bad sector.".into(), "watch"));
    assert_eq!(look(&[(5, true, 100, 100, 10)], true).0, Level::Good);
    assert_eq!(look(&[(5, true, 100, 100, 11)], true), (Level::Watch, "The disk replaced 11 bad sectors.".into(), "watch"));
    // other trouble keeps its warning
    assert_eq!(look(&[(5, true, 100, 100, 1), (187, false, 100, 100, 2)], true), (Level::Watch, "The disk had errors that it could not correct.".into(), "watch"));
    assert_eq!(look(&[(5, true, 100, 100, 1), (197, false, 100, 100, 1)], true).0, Level::Watch);
}

#[test]
fn smart_levels_and_reasons() {
    let limits = limits_block(&[(5, 36)]);
    let bad = smart_block(&[(5, true, 30, 30, 900), (197, false, 100, 100, 8)]);
    let (h, rows) = ata::smart(&bad, Some(&limits), None, false, "X").unwrap();
    assert_eq!(h.level, Level::Failing);
    assert_eq!(h.reason, "\"Replaced (bad) sectors\" is below the limit of the disk maker.");
    assert_eq!(rows[0].state, "bad");
    let (h, _) = ata::smart(&bad, None, None, false, "X").unwrap();
    assert_eq!((h.level, h.reason.as_str()), (Level::Watch, "The disk can't read 8 of its sectors."));
    let (h, _) = ata::smart(&smart_block(GOOD), None, Some(true), false, "X").unwrap();
    assert_eq!(h.reason, "The disk reports that it will fail soon.");
    let worn = smart_block(&[(231, true, 5, 5, 0)]);
    let (h, _) = ata::smart(&worn, None, None, true, "X").unwrap();
    assert_eq!((h.wear_percent, h.life_left_percent, h.level), (Some(95), Some(5), Level::Watch));
}

#[test]
fn damaged_smart_data() {
    let mut b = smart_block(GOOD);
    b[100] ^= 1;
    assert!(ata::smart(&b, None, None, false, "X").is_none());
    assert!(ata::smart(&b[..100], None, None, false, "X").is_none());
    assert!(ata::smart(&smart_block(&[]), None, None, false, "X").is_none());
    assert!(ata::selftest_status(&b).is_none());
    assert!(ata::selftest_log(&[7u8; 40], 512).is_empty());
    // damaged limits are not used
    let mut limits = limits_block(&[(5, 200)]);
    limits[5] ^= 1;
    let (h, _) = ata::smart(&smart_block(GOOD), Some(&limits), None, false, "X").unwrap();
    assert_eq!(h.level, Level::Good);
}

#[test]
fn self_test_of_an_ata_disk() {
    let mut data = smart_block(GOOD);
    data[363] = 0xF3;
    sum(&mut data);
    let t = ata::selftest_status(&data).unwrap();
    assert_eq!((t.running, t.percent_done, t.minutes_short, t.minutes_long), (true, Some(70), Some(2), Some(300)));
    let mut log = vec![0u8; 512];
    let entry = |log: &mut [u8], i: usize, kind: u8, status: u8, hours: u16, lba: u32| {
        let e = &mut log[2 + i * 24..26 + i * 24];
        e[0] = kind;
        e[1] = status;
        e[2..4].copy_from_slice(&hours.to_le_bytes());
        e[5..9].copy_from_slice(&lba.to_le_bytes());
    };
    entry(&mut log, 0, 1, 0x00, 100, 0);
    entry(&mut log, 1, 2, 0x70, 200, 1000);
    log[508] = 2;
    sum(&mut log);
    let list = ata::selftest_log(&log, 512);
    assert_eq!(list.len(), 2);
    assert_eq!((list[0].kind, list[0].ok, list[0].hours, list[0].offset), ("long", Some(false), 200, Some(512_000)));
    assert_eq!((list[1].kind, list[1].ok, list[1].offset), ("short", Some(true), None));
}

#[test]
fn whole_operations_on_an_ata_disk() {
    let fake = Fake { identify: identify_block(5400), data: smart_block(GOOD), limits: limits_block(&[(5, 36)]), ..Fake::default() };
    let disk = probe(found(Style::Ata, &fake)).unwrap();
    assert_eq!(disk.kind(), "ata");
    let (rows, done) = disk.report().unwrap();
    assert_eq!(rows.len(), GOOD.len());
    assert_eq!(done["level"], "good");
    assert_eq!(done["kind"], "ata");
    assert_eq!(done["selftest"]["minutes_long"], 300);
    assert_eq!(done["wear_percent"], serde_json::Value::Null);
    assert_eq!(disk.areas().native_sectors, None, "a native size below the current size is not true");

    let larger = Fake { native: 976_776_624 + 2047, ..fake.clone() };
    assert_eq!(probe(found(Style::Ata, &larger)).unwrap().areas().native_sectors, Some(976_778_672));

    let (rows, done) = selftest_on(&disk, "start", true).unwrap();
    assert!(rows.is_empty());
    assert_eq!((done["running"].as_bool(), done["minutes"].as_u64()), (Some(true), Some(300)));
    selftest_on(&disk, "stop", false).unwrap();
    let log = fake.log.lock().unwrap();
    assert!(log.contains(&"ata b0 d4 c24f02".to_string()));
    assert!(log.contains(&"ata b0 d4 c24f7f".to_string()));
}

#[test]
fn smart_that_is_off_or_damaged() {
    let mut off = identify_block(1);
    put_word(&mut off, 85, 0);
    let disk = probe(found(Style::Ata, &Fake { identify: off, ..Fake::default() })).unwrap();
    assert_eq!(disk.report().unwrap_err().text, "SMART is turned off on this disk.");
    let mut damaged = smart_block(GOOD);
    damaged[100] ^= 1;
    let disk = probe(found(Style::Ata, &Fake { identify: identify_block(1), data: damaged, ..Fake::default() })).unwrap();
    assert_eq!(disk.report().unwrap_err().code, "io");
    assert_eq!(probe(found(Style::Ata, &Fake::default())).err().unwrap().code, "unsupported");
}

// --- NVMe ------------------------------------------------------------------------------------------------------------

#[test]
fn nvme_health_log() {
    let (h, rows) = nvme::health(&health_log()).unwrap();
    assert_eq!((h.level, h.celsius, h.wear_percent, h.life_left_percent), (Level::Good, Some(40), Some(8), Some(92)));
    assert_eq!((h.hours, h.bytes_written, h.spare_percent), (Some(955), Some(512_000_000), Some(100)));
    assert!(rows.iter().any(|r| r.name == "Hours powered on" && r.raw == Some(955)));

    let mut b = health_log();
    b[0] = 0x04;
    assert_eq!(nvme::health(&b).unwrap().0.level, Level::Failing);
    b[0] = 0;
    b[3] = 5;
    assert_eq!(nvme::health(&b).unwrap().0.reason, "The disk has too little spare space.");
    b[3] = 100;
    b[160] = 1;
    assert_eq!(nvme::health(&b).unwrap().0.level, Level::Watch);
    b[168] = 1; // above 64 bits
    assert_eq!(nvme::health(&b).unwrap().0.media_errors, Some(u64::MAX));
    assert!(nvme::health(&[0u8; 512]).is_none());
    assert!(nvme::health(&b[..200]).is_none());
}

#[test]
fn nvme_self_test() {
    let mut c = vec![0u8; 4096];
    c[4..10].copy_from_slice(b"SERIAL");
    c[24..29].copy_from_slice(b"MODEL");
    c[256] = 0x10;
    c[316] = 5;
    let mut log = vec![0u8; 564];
    log[0] = 2;
    log[1] = 40;
    log[4] = 0x27; // long, failed
    log[4 + 2] = 0x02;
    log[4 + 4..4 + 12].copy_from_slice(&50u64.to_le_bytes());
    log[4 + 16..4 + 24].copy_from_slice(&10u64.to_le_bytes());
    for e in 1..20 {
        log[4 + e * 28] = 0x0F;
    }
    let fake = Fake { controller: c, health: health_log(), testlog: log, ..Fake::default() };
    let disk = probe(found(Style::Nvme(None), &fake)).unwrap();
    let t = disk.selftest().unwrap();
    assert_eq!((t.running, t.percent_done, t.minutes_long, t.log.len()), (true, Some(40), Some(5), 1));
    assert_eq!((t.log[0].kind, t.log[0].ok, t.log[0].hours, t.log[0].offset), ("long", Some(false), 50, Some(5120)));
    assert_eq!(selftest_on(&disk, "start", false).unwrap_err().code, "busy");
    selftest_on(&disk, "stop", false).unwrap();
    assert!(fake.log.lock().unwrap().contains(&"nvme selftest 15".to_string()));
    assert!(nvme::selftest_log(&[0, 0], 512).is_none());
    assert!(nvme::controller(&[0u8; 4096]).is_none());
}

// --- SCSI ------------------------------------------------------------------------------------------------------------

#[test]
fn scsi_log_pages() {
    let p = scsi::Pages {
        temperature: page(0x0D, &[(0, &[0, 31]), (1, &[0, 60])]),
        read_errors: page(0x03, &[(3, &[0, 0, 0, 7]), (5, &[0, 0, 1, 0, 0, 0, 0, 0]), (6, &[0, 0, 0, 0])]),
        write_errors: page(0x02, &[(6, &[0, 0, 0, 2])]),
        start_stop: page(0x0E, &[(4, &[0, 0, 0, 90])]),
        background: page(0x15, &[(0, &[0, 0, 0x17, 0x70, 0, 0])]), // 6000 minutes
        endurance: page(0x11, &[(1, &[0, 0, 0, 12])]),
        exceptions: page(0x2F, &[(0, &[0, 0, 31])]),
        grown_defects: scsi::defect_count(&[0, 0x0D, 0, 16]),
        ..scsi::Pages::default()
    };
    let (h, rows) = scsi::health(&p).unwrap();
    assert_eq!((h.celsius, h.hours, h.starts, h.wear_percent), (Some(31), Some(100), Some(90), Some(12)));
    assert_eq!((h.media_errors, h.bad_sectors, h.bytes_read), (Some(2), Some(2), Some(1 << 40)));
    assert_eq!((h.level, h.reason.as_str()), (Level::Watch, "The disk had errors that it could not correct."));
    assert!(rows.len() > 6);
    let failing = scsi::Pages { exceptions: page(0x2F, &[(0, &[0x5D, 0x10, 30])]), ..scsi::Pages::default() };
    assert_eq!(scsi::health(&failing).unwrap().0.level, Level::Failing);
    assert!(scsi::health(&scsi::Pages::default()).is_none());
    // cut pages and lengths that are not true
    for cut in 0..p.read_errors.len() {
        let _ = scsi::parameters(&p.read_errors[..cut], 0x03);
    }
    assert!(scsi::parameters(&[3, 0, 0xFF, 0xFF, 0, 1, 0, 200, 1], 0x03).is_empty());
}

#[test]
fn scsi_self_test() {
    let mut d = [0u8; 16];
    d[0] = 2 << 5 | 7;
    d[2..4].copy_from_slice(&500u16.to_be_bytes());
    d[4..12].copy_from_slice(&100u64.to_be_bytes());
    let t = scsi::selftest_log(&page(0x10, &[(1, &d), (2, &[0; 16])]), 4096);
    assert_eq!(t.log.len(), 1);
    assert_eq!((t.log[0].kind, t.log[0].ok, t.log[0].hours, t.log[0].offset), ("long", Some(false), 500, Some(409_600)));
    let mut sense = [0u8; 18];
    sense[0] = 0x70;
    sense[12] = 0x04;
    sense[13] = 0x09;
    sense[15] = 0x80;
    sense[16] = 0x80;
    assert_eq!(scsi::progress(&sense), Some(50));
    assert_eq!(scsi::progress(&sense[..10]), None);

    let fake = Fake { pages: vec![page(0x10, &[(1, &d)])], ..Fake::default() };
    let disk = probe(found(Style::Scsi, &fake)).unwrap();
    selftest_on(&disk, "start", false).unwrap();
    assert!(fake.log.lock().unwrap().contains(&"scsi 1d 20".to_string()));
}

// --- bridges ---------------------------------------------------------------------------------------------------------

#[test]
fn command_blocks_of_the_bridges() {
    let tf = Ata { command: 0xB0, features: 0xD0, count: 1, lba: 0xC24F00, device: 0 };
    assert_eq!(sat16(&tf, true), [0x85, 0x08, 0x0E, 0, 0xD0, 0, 1, 0, 0, 0, 0x4F, 0, 0xC2, 0, 0xB0, 0]);
    assert_eq!(sat12(&tf, true), [0xA1, 0x08, 0x0E, 0xD0, 1, 0, 0x4F, 0xC2, 0, 0xB0, 0, 0]);
    let max = Ata { command: 0x27, device: 0x40, ..Ata::default() };
    assert_eq!(sat16(&max, false), [0x85, 0x07, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0x27, 0]);
    assert_eq!(vendor_ata(Bridge::JMicron, &tf, 512).unwrap(), [0xDF, 0x10, 0, 2, 0, 0xD0, 1, 0, 0x4F, 0xC2, 0xA0, 0xB0]);
    assert_eq!(vendor_ata(Bridge::Sunplus, &tf, 512).unwrap(), [0xF8, 0, 0x22, 0x10, 1, 0xD0, 1, 0, 0x4F, 0xC2, 0xA0, 0xB0]);
    assert_eq!(vendor_ata(Bridge::Cypress, &tf, 512).unwrap()[..2], [0x24, 0x24]);
    assert!(vendor_ata(Bridge::JMicron, &tf, 0).is_none());
    assert!(vendor_ata(Bridge::JMicron, &max, 512).is_none());
}

#[test]
fn registers_from_sense_data() {
    let mut s = [0u8; 22];
    s[0] = 0x72;
    s[7] = 14;
    s[8] = 0x09;
    s[9] = 0x0C;
    s[10] = 1; // 48-bit
    s[13] = 2; // count
    s[14] = 0x04; // LBA 31:24
    s[15] = 0x11;
    s[17] = 0x22;
    s[19] = 0x33;
    s[21] = 0x50;
    let r = sat_registers(&s).unwrap();
    assert_eq!((r.status, r.count, r.lba), (0x50, 2, 0x0433_2211));
    let fixed = [0x70, 0, 1, 0, 0x50, 0x40, 1, 10, 0, 0, 0xF4, 0x2C, 0, 0x1D];
    assert_eq!(sat_registers(&fixed).unwrap().lba >> 8, 0x2CF4);
    for cut in 0..s.len() {
        let _ = sat_registers(&s[..cut]);
    }
    assert!(sat_registers(&[]).is_none());
}

/// A bridge that answers each read with the same bytes.
struct FakePort(Arc<Mutex<Vec<Vec<u8>>>>, Vec<u8>);
impl Port for FakePort {
    fn send(&self, cdb: &[u8], data: Data, _: u32) -> io::Result<Reply> {
        self.0.lock().unwrap().push(cdb.to_vec());
        Ok(match data {
            Data::In(d) => {
                let n = d.len().min(self.1.len());
                d[..n].copy_from_slice(&self.1[..n]);
                Reply { status: 0, got: n, sense: Vec::new() }
            }
            _ => Reply::default(),
        })
    }
}

#[test]
fn nvme_behind_a_usb_bridge() {
    for (bridge, opcode) in [(Bridge::NvmeJMicron, 0xA1), (Bridge::NvmeRealtek, 0xE4), (Bridge::NvmeAsmedia, 0xE6)] {
        let sent = Arc::default();
        let wire = Scsi { port: Arc::new(FakePort(Arc::clone(&sent), health_log())), bridge };
        let gate = Gate::new(Box::new(wire));
        let mut b = vec![0u8; 512];
        gate.nvme_log(2, 0xFFFF_FFFF, &mut b).unwrap();
        assert!(nvme::health(&b).is_some());
        assert_eq!(sent.lock().unwrap().last().unwrap()[0], opcode);
        assert!(gate.nvme_selftest(1, 1).is_err(), "no self-test through a bridge");
    }
}

#[test]
fn a_vendor_command_goes_only_to_the_bridge_of_that_vendor() {
    let vendor = |s: &Style| {
        matches!(s, Style::Nvme(Some(_)) | Style::Bridged(Bridge::JMicron | Bridge::Cypress | Bridge::Sunplus))
    };
    for bus in [Bus::Ata, Bus::Nvme, Bus::Scsi, Bus::Usb, Bus::None] {
        assert!(!styles(bus, 0x0781).iter().any(vendor));
    }
    assert!(styles(Bus::Usb, 0x0BDA).contains(&Style::Nvme(Some(Bridge::NvmeRealtek))));
    assert!(!styles(Bus::Usb, 0x152D).contains(&Style::Bridged(Bridge::Sat12)));
    assert!(styles(Bus::None, 0).is_empty());
}
