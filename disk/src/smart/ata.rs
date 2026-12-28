//! ATA disks: IDENTIFY DEVICE, the SMART data and limits, the self-test log. All functions here are pure: they read bytes.
use super::health::{size_text, Health, Level, Row, SelfTest, TestResult};

/// Word `n` of a block of IDENTIFY data. 0 when the block is too short.
pub fn word(b: &[u8], n: usize) -> u16 {
    b.get(n * 2..n * 2 + 2).map_or(0, |w| u16::from_le_bytes([w[0], w[1]]))
}

/// A text of IDENTIFY: the two bytes of each word are in the wrong order.
fn text(b: &[u8], first: usize, words: usize) -> String {
    let mut s = String::new();
    for n in first..first + words {
        for c in word(b, n).to_be_bytes() {
            if (0x20..0x7F).contains(&c) {
                s.push(c as char);
            }
        }
    }
    s.trim().to_string()
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Identity {
    pub serial: String,
    pub firmware: String,
    pub model: String,
    /// The number of sectors that the disk gives to the system now.
    pub sectors: u64,
    pub lba48: bool,
    /// 0: no moving parts.
    pub rpm: Option<u32>,
    /// SATA speed in Gb/s, as text.
    pub link_now: Option<&'static str>,
    pub link_max: Option<&'static str>,
    pub trim: bool,
    pub smart: bool,
    pub smart_on: bool,
    pub selftest: bool,
    pub hpa: bool,
    pub dco: bool,
}

fn sata_speed(generation: u16) -> Option<&'static str> {
    match generation {
        1 => Some("SATA 1.5 Gb/s"),
        2 => Some("SATA 3 Gb/s"),
        3 => Some("SATA 6 Gb/s"),
        _ => None,
    }
}

/// None: the bytes are not the answer of an ATA disk.
pub fn identify(b: &[u8]) -> Option<Identity> {
    if b.len() < 512 || word(b, 0) & 0x8000 != 0 || b[..512].iter().all(|c| *c == 0) || b[..512].iter().all(|c| *c == 0xFF) {
        return None;
    }
    let w = |n| word(b, n);
    let valid = |v: u16| v != 0 && v != 0xFFFF;
    let supported = valid(w(83)) && w(83) & 0xC000 == 0x4000;
    let lba48 = supported && w(83) & (1 << 10) != 0;
    let wide = (0..4).fold(0u64, |a, i| a | u64::from(w(100 + i)) << (16 * i));
    let narrow = u64::from(w(60)) | u64::from(w(61)) << 16;
    let caps = if valid(w(76)) { w(76) } else { 0 };
    let max = [3u16, 2, 1].into_iter().find(|g| caps & (1 << g) != 0).and_then(sata_speed);
    let now = if caps != 0 && valid(w(77)) { sata_speed((w(77) >> 1) & 7) } else { None };
    Some(Identity {
        serial: text(b, 10, 10),
        firmware: text(b, 23, 4),
        model: text(b, 27, 20),
        sectors: if lba48 && wide != 0 { wide } else { narrow },
        lba48,
        rpm: match w(217) {
            1 => Some(0),
            v @ 0x0401..=0xFFFE => Some(u32::from(v)),
            _ => None,
        },
        link_now: now,
        link_max: max,
        trim: valid(w(169)) && w(169) & 1 != 0,
        smart: valid(w(82)) && w(82) & 1 != 0,
        smart_on: valid(w(85)) && w(85) & 1 != 0,
        selftest: valid(w(84)) && w(84) & 2 != 0,
        hpa: valid(w(82)) && w(82) & (1 << 10) != 0,
        dco: supported && w(83) & (1 << 11) != 0,
    })
}

/// The real number of sectors from DEVICE CONFIGURATION IDENTIFY.
pub fn dco_sectors(b: &[u8]) -> Option<u64> {
    if b.len() < 512 || word(b, 0) == 0 || word(b, 0) == 0xFFFF {
        return None;
    }
    let last = (0..4).fold(0u64, |a, i| a | u64::from(word(b, 3 + i)) << (16 * i));
    (last != 0 && last < 1 << 48).then(|| last + 1)
}

pub fn sum_ok(b: &[u8]) -> bool {
    b.len() >= 512 && b[..512].iter().fold(0u8, |s, c| s.wrapping_add(*c)) == 0
}

const NAMES: &[(u8, &str)] = &[
    (1, "Read error rate"), (2, "Throughput performance"), (3, "Time to spin up"), (4, "Start and stop count"),
    (5, "Replaced (bad) sectors"), (6, "Read channel margin"), (7, "Seek error rate"), (8, "Seek time performance"),
    (9, "Hours powered on"), (10, "Spin-up retries"), (11, "Calibration retries"), (12, "Times powered on"), (13, "Soft read error rate"),
    (22, "Helium level"), (23, "Helium condition, lower part"), (24, "Helium condition, upper part"), (148, "Total erase count (SLC)"),
    (149, "Highest erase count (SLC)"), (150, "Lowest erase count (SLC)"), (160, "Uncorrectable sectors (offline)"),
    (161, "Spare blocks"), (163, "First bad blocks"), (164, "Total erase count"), (165, "Highest erase count"),
    (166, "Lowest erase count"), (167, "Average erase count"), (168, "Rated erase count"), (169, "Remaining life"),
    (170, "Spare blocks left"), (171, "Failed writes to flash"), (172, "Failed erases of flash"), (173, "Wear leveling count"),
    (174, "Unexpected power losses"), (175, "Power loss protection test"), (176, "Failed erases (chip)"),
    (177, "Wear leveling count"), (178, "Used spare blocks (chip)"), (179, "Used spare blocks"), (180, "Unused spare blocks"),
    (181, "Failed writes to flash"), (182, "Failed erases"), (183, "Link speed drops or bad blocks"), (184, "Data path errors"),
    (185, "Head stability"), (186, "Vibration during work"), (187, "Errors that the disk could not correct"),
    (188, "Commands that timed out"), (189, "Writes with the head too high"), (190, "Airflow temperature"), (191, "Shock errors"),
    (192, "Head retracts after power loss"), (193, "Head load and unload count"), (194, "Temperature"), (195, "Errors corrected by ECC"),
    (196, "Sector replacement events"), (197, "Sectors that wait for replacement"), (198, "Unreadable sectors (offline test)"),
    (199, "Cable transfer errors (CRC)"), (200, "Write error rate"), (201, "Soft read errors"), (202, "Life used or address mark errors"),
    (203, "Run-out cancels"), (204, "Soft ECC corrections"), (205, "Thermal asperity rate"), (206, "Head flying height"),
    (207, "Spin high current"), (208, "Spin buzz"), (209, "Offline seek performance"), (210, "Vibration during write"),
    (211, "Vibration during write"), (212, "Shock during write"), (220, "Platter shift"), (221, "Shock errors"),
    (222, "Hours with loaded heads"), (223, "Head load retries"), (224, "Head load friction"), (225, "Head load and unload count"),
    (226, "Head load time"), (227, "Torque corrections"), (228, "Head retracts after power off"), (230, "Life curve or head amplitude"),
    (231, "Life left"), (232, "Spare space left"), (233, "Media wear indicator"), (234, "Average and highest erase count"),
    (235, "Good and system blocks"), (240, "Hours with the heads in flight"), (241, "Total data written"), (242, "Total data read"),
    (243, "Total data written (upper part)"), (244, "Total data read (upper part)"), (245, "Flash writes"),
    (246, "Sectors written by the computer"), (247, "Pages written by the computer"), (248, "Pages written by the disk itself"),
    (249, "Data written to flash"), (250, "Read retries"), (251, "Lowest spare blocks"), (252, "New bad flash blocks"),
    (254, "Free fall events"),
];

pub fn name(id: u8) -> Option<&'static str> {
    NAMES.iter().find(|n| n.0 == id).map(|n| n.1)
}

#[derive(Debug, Clone, Copy)]
struct Attr {
    id: u8,
    prefail: bool,
    value: u8,
    worst: u8,
    raw: [u8; 6],
    limit: Option<u8>,
}
impl Attr {
    fn number(&self) -> u64 {
        self.raw.iter().rev().fold(0, |a, b| a << 8 | u64::from(*b))
    }
    fn low(&self) -> u64 {
        self.number() & 0xFFFF_FFFF
    }
    fn below(&self) -> bool {
        self.limit.is_some_and(|l| l != 0 && l != 0xFE && self.value != 0 && self.value <= l)
    }
}

fn attributes(data: &[u8], limits: Option<&[u8]>) -> Vec<Attr> {
    let mut list: Vec<Attr> = Vec::new();
    for p in data[2..362].as_chunks::<12>().0 {
        if p[0] == 0 || list.iter().any(|a| a.id == p[0]) {
            continue;
        }
        let limit = limits.and_then(|t| t[2..362].as_chunks::<12>().0.iter().find(|e| e[0] == p[0]).map(|e| e[1]));
        let raw = [p[5], p[6], p[7], p[8], p[9], p[10]];
        list.push(Attr { id: p[0], prefail: p[1] & 1 != 0, value: p[3], worst: p[4], raw, limit });
    }
    list
}

fn raw_text(a: &Attr, seagate: bool) -> String {
    let r = a.raw;
    let n = a.number();
    let pair = |i: usize| u64::from(u16::from_le_bytes([r[i], r[i + 1]]));
    match a.id {
        190 | 194 => {
            let (now, low, high) = (r[0], r[2], r[4]);
            if now == 0 || now >= 120 {
                n.to_string()
            } else if low > 0 && low <= now && high >= now && high < 120 {
                format!("{now} °C (lowest {low}, highest {high})")
            } else {
                format!("{now} °C")
            }
        }
        3 if pair(0) > 0 => format!("{} ms", pair(0)),
        // some disks count minutes or milliseconds in the upper bytes
        9 | 240 => format!("{} hours", a.low()),
        // Seagate: errors in the upper 16 bits, operations in the lower 32 bits
        1 | 7 | 195 if seagate => format!("{} errors in {} operations", n >> 32, a.low()),
        188 if seagate => format!("{} total, {} over 5 s, {} over 7.5 s", pair(0), pair(2), pair(4)),
        _ => n.to_string(),
    }
}

/// The values of the SMART data. None: the data is damaged or empty. `status`: the answer of SMART STATUS (None: not known).
/// `ssd`: the disk has no moving parts.
pub fn smart(data: &[u8], limits: Option<&[u8]>, failing: Option<bool>, ssd: bool, model: &str) -> Option<(Health, Vec<Row>)> {
    if !sum_ok(data) {
        return None;
    }
    let limits = limits.filter(|t| sum_ok(t));
    let list = attributes(data, limits);
    if list.is_empty() {
        return None;
    }
    let get = |id: u8| list.iter().find(|a| a.id == id);
    let low = |id: u8| get(id).map(Attr::low);
    let upper = model.to_ascii_uppercase();
    let seagate = upper.starts_with("ST") || upper.contains("SEAGATE");

    let mut h = Health { level: Level::Good, detailed: true, ..Health::default() };
    h.celsius = get(194).or_else(|| get(190)).map(|a| u64::from(a.raw[0])).filter(|c| *c > 0 && *c < 120);
    h.hours = low(9).filter(|v| *v < 1_000_000);
    if get(5).is_some() || get(197).is_some() {
        h.bad_sectors = Some(low(5).unwrap_or(0) + low(197).unwrap_or(0));
    }
    if get(187).is_some() || get(198).is_some() {
        h.media_errors = Some(low(187).unwrap_or(0).max(low(198).unwrap_or(0)));
    }
    h.unsafe_stops = low(174).or_else(|| low(192));
    // Attribute 241 counts sectors of 512 bytes on most disks, and 32 MB or 1 GB on others. A small number is not clear.
    let sectors = |id: u8| get(id).map(Attr::number).filter(|v| *v >= 20_000_000 && *v < 1 << 44).map(|v| v * 512);
    h.bytes_written = sectors(241);
    h.bytes_read = sectors(242);
    h.starts = low(12);
    h.cable_errors = low(199);
    h.spare_percent = get(232).map(|a| u64::from(a.value)).filter(|v| ssd && *v <= 100);
    if ssd {
        // the normalized value of these goes from 100 (new) down
        h.wear_percent = [231, 233, 202, 177, 173]
            .iter()
            .filter_map(|id| get(*id))
            .find(|a| (1..=100).contains(&a.value))
            .map(|a| 100 - u64::from(a.value));
        h.life_left_percent = h.wear_percent.map(|w| 100 - w);
    }

    if failing == Some(true) {
        h.raise(Level::Failing, "The disk reports that it will fail soon.");
    }
    for a in list.iter().filter(|a| a.below()) {
        let what = name(a.id).map_or_else(|| format!("Value {}", a.id), |n| format!("\"{n}\""));
        h.raise(if a.prefail { Level::Failing } else { Level::Watch }, format!("{what} is below the limit of the disk maker."));
    }
    if let Some(n) = low(197).filter(|n| *n > 0) {
        h.raise(Level::Watch, format!("The disk can't read {n} of its sectors."));
    }
    if h.media_errors.is_some_and(|n| n > 0) {
        h.raise(Level::Watch, "The disk had errors that it could not correct.");
    }
    if let Some(n) = low(5).filter(|n| *n > 0) {
        if !ssd {
            h.raise(Level::Watch, super::health::replaced_text(n));
        }
    }
    if h.wear_percent.is_some_and(|w| w >= 90) {
        h.raise(Level::Watch, "The disk is near the end of its planned life.");
    }
    if ssd {
        h.note_blocks(low(5).unwrap_or(0));
    }

    let rows = list
        .iter()
        .map(|a| {
            let state = if a.below() {
                if a.prefail { "bad" } else { "watch" }
            } else if a.id == 5 && h.level == Level::Good {
                "ok"
            } else if matches!(a.id, 5 | 187 | 197 | 198 | 199) && a.low() > 0 {
                "watch"
            } else {
                "ok"
            };
            let raw_text = if matches!(a.id, 241 | 242) && sectors(a.id).is_some() {
                size_text(a.number() * 512)
            } else {
                raw_text(a, seagate)
            };
            Row {
                n: u32::from(a.id),
                name: name(a.id).map_or_else(|| format!("Maker value {}", a.id), str::to_string),
                value: Some(u64::from(a.value)),
                worst: Some(u64::from(a.worst)),
                limit: a.limit.map(u64::from),
                raw: Some(a.number()),
                raw_text,
                state,
            }
        })
        .collect();
    Some((h, rows))
}

/// The state of the self-test in the SMART data, and the minutes that each test needs.
pub fn selftest_status(data: &[u8]) -> Option<SelfTest> {
    if !sum_ok(data) {
        return None;
    }
    let exec = data[363];
    let running = exec >> 4 == 0xF;
    let long = match data[373] {
        0xFF => u64::from(u16::from_le_bytes([data[375], data[376]])),
        m => u64::from(m),
    };
    Some(SelfTest {
        supported: data[367] & 0x10 != 0,
        running,
        percent_done: running.then(|| 100 - u64::from((exec & 0x0F).min(10)) * 10),
        minutes_short: Some(u64::from(data[372])).filter(|m| *m > 0),
        minutes_long: Some(long).filter(|m| *m > 0),
        log: Vec::new(),
    })
}

/// The self-test log (SMART log 06h), newest first. `sector`: the size of a sector in bytes.
pub fn selftest_log(b: &[u8], sector: u64) -> Vec<TestResult> {
    let mut list = Vec::new();
    if !sum_ok(b) {
        return list;
    }
    let newest = usize::from(b[508]);
    if newest == 0 || newest > 21 {
        return list;
    }
    for i in 0..21 {
        let at = 2 + (newest - 1 + 21 - i) % 21 * 24;
        let e = &b[at..at + 24];
        if e.iter().all(|c| *c == 0) {
            continue;
        }
        let kind = match e[0] & 0x7F {
            1 => "short",
            2 => "long",
            3 => "transport",
            4 => "selective",
            _ => "other",
        };
        let (result, ok) = match e[1] >> 4 {
            0 => ("The test found no error.", Some(true)),
            1 => ("The test was stopped.", None),
            2 => ("A restart of the disk stopped the test.", None),
            3 => ("The test could not finish.", Some(false)),
            4 => ("The test failed.", Some(false)),
            5 => ("The test failed: electrical part.", Some(false)),
            6 => ("The test failed: motor or heads.", Some(false)),
            7 => ("The test failed: the disk can't read a place.", Some(false)),
            8 => ("The test failed: damage by a shock is possible.", Some(false)),
            15 => ("The test is in work.", None),
            _ => ("The result is not known.", None),
        };
        let lba = u64::from(u32::from_le_bytes([e[5], e[6], e[7], e[8]]));
        let offset = (ok == Some(false) && lba != 0 && lba != 0xFFFF_FFFF).then(|| lba.saturating_mul(sector));
        list.push(TestResult { kind, result, ok, hours: u64::from(u16::from_le_bytes([e[2], e[3]])), offset });
    }
    list
}
