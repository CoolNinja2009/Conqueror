//! NVMe disks: the controller data, the health log and the self-test log. All functions here are pure.
//! The levels are the same as in win_disks_parse_nvme (src/plat/win/disks.c).
use super::health::{size_text, Health, Level, Row, SelfTest, TestResult};

fn le(b: &[u8], at: usize, len: usize) -> u64 {
    b.get(at..at + len).map_or(0, |s| s.iter().rev().fold(0, |a, c| a << 8 | u64::from(*c)))
}
/// A counter of 16 bytes, cut to the largest number of 8 bytes.
fn le128(b: &[u8], at: usize) -> u64 {
    if le(b, at + 8, 8) != 0 { u64::MAX } else { le(b, at, 8) }
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Controller {
    pub serial: String,
    pub model: String,
    pub firmware: String,
    pub selftest: bool,
    /// Minutes of the long self-test. 0: not told.
    pub long_minutes: u64,
}

pub fn controller(b: &[u8]) -> Option<Controller> {
    if b.len() < 4096 || b[..80].iter().all(|c| *c == 0) || b[..80].iter().all(|c| *c == 0xFF) {
        return None;
    }
    let text = |a: usize, n: usize| b[a..a + n].iter().filter(|c| (0x20..0x7F).contains(*c)).map(|c| *c as char).collect::<String>();
    Some(Controller {
        serial: text(4, 20).trim().into(),
        model: text(24, 40).trim().into(),
        firmware: text(64, 8).trim().into(),
        selftest: le(b, 256, 2) & 0x10 != 0,
        long_minutes: le(b, 316, 2),
    })
}

/// The health log (page 02h). None: the bytes are not a log.
pub fn health(b: &[u8]) -> Option<(Health, Vec<Row>)> {
    if b.len() < 512 || b[..512].iter().all(|c| *c == 0) || b[..512].iter().all(|c| *c == 0xFF) {
        return None;
    }
    let (warn, spare, threshold, used) = (b[0], u64::from(b[3]), u64::from(b[4]), u64::from(b[5]));
    let kelvin = le(b, 1, 2);
    let units = |at| le128(b, at).saturating_mul(512_000);
    let mut h = Health { level: Level::Good, detailed: true, ..Health::default() };
    h.celsius = (200..=500).contains(&kelvin).then(|| kelvin - 273);
    h.wear_percent = Some(used);
    h.life_left_percent = Some(100u64.saturating_sub(used));
    h.spare_percent = Some(spare).filter(|v| *v <= 100);
    h.hours = Some(le128(b, 128));
    h.starts = Some(le128(b, 112));
    h.unsafe_stops = Some(le128(b, 144));
    h.media_errors = Some(le128(b, 160));
    h.bytes_read = Some(units(32));
    h.bytes_written = Some(units(48));

    let low_spare = warn & 0x01 != 0 || (threshold <= 100 && spare < threshold);
    let why = if warn & 0x08 != 0 {
        Some("The disk changed to read only.")
    } else if warn & 0x04 != 0 {
        Some("The disk reports that it is not reliable.")
    } else if warn & 0x10 != 0 {
        Some("The backup of the disk cache failed.")
    } else if low_spare {
        Some("The disk has too little spare space.")
    } else {
        None
    };
    if let Some(why) = why {
        h.raise(Level::Failing, why);
    } else {
        let why = if warn & 0x02 != 0 {
            Some("The temperature of the disk is out of its range.")
        } else if warn & 0x20 != 0 {
            Some("A memory region of the disk changed to read only.")
        } else if le128(b, 160) > 0 {
            Some("The disk had media errors.")
        } else if used >= 100 {
            Some("The disk is past its planned life.")
        } else if used >= 90 {
            Some("The disk is near the end of its planned life.")
        } else {
            None
        };
        if let Some(why) = why {
            h.raise(Level::Watch, why);
        }
    }

    let state = |bad: bool, level: &'static str| if bad { level } else { "ok" };
    let mut rows = Vec::new();
    let mut row = |name: &str, raw: u64, text: String, state: &'static str| rows.push(Row::plain(rows.len() as u32 + 1, name, raw, text, state));
    let plain = |v: u64| v.to_string();
    row("Warnings of the disk", u64::from(warn), if warn == 0 { "none".into() } else { format!("0x{warn:02X}") }, state(warn != 0, "bad"));
    if let Some(c) = h.celsius {
        row("Temperature", c, format!("{c} °C"), state(warn & 0x02 != 0, "watch"));
    }
    row("Spare space left", spare, format!("{spare} %"), state(low_spare, "bad"));
    row("Spare space limit", threshold, format!("{threshold} %"), "ok");
    row("Planned life used", used, format!("{used} %"), state(used >= 90, "watch"));
    row("Total data read", units(32), size_text(units(32)), "ok");
    row("Total data written", units(48), size_text(units(48)), "ok");
    for (name, at, level) in [
        ("Read commands", 64, ""),
        ("Write commands", 80, ""),
        ("Minutes busy with commands", 96, ""),
        ("Times powered on", 112, ""),
        ("Hours powered on", 128, ""),
        ("Unsafe shutdowns", 144, ""),
        ("Media errors", 160, "watch"),
        ("Entries in the error log", 176, ""),
    ] {
        let v = le128(b, at);
        row(name, v, plain(v), state(!level.is_empty() && v > 0, "watch"));
    }
    let (warm, hot) = (le(b, 192, 4), le(b, 196, 4));
    row("Minutes over the warning temperature", warm, plain(warm), "ok");
    row("Minutes over the critical temperature", hot, plain(hot), state(hot > 0, "watch"));
    for i in 0..8 {
        let k = le(b, 200 + i * 2, 2);
        if (200..=500).contains(&k) {
            row(&format!("Temperature sensor {}", i + 1), k - 273, format!("{} °C", k - 273), "ok");
        }
    }
    Some((h, rows))
}

/// The self-test log (page 06h), newest first. `sector`: the size of a sector in bytes.
pub fn selftest_log(b: &[u8], sector: u64) -> Option<SelfTest> {
    if b.len() < 4 {
        return None;
    }
    let running = b[0] & 0x0F != 0;
    let mut t = SelfTest { supported: true, running, percent_done: running.then(|| u64::from(b[1] & 0x7F).min(100)), ..SelfTest::default() };
    for e in b[4..].as_chunks::<28>().0.iter().take(20) {
        let (code, kind) = (e[0] & 0x0F, e[0] >> 4);
        if code == 0x0F || !(1..=2).contains(&kind) {
            continue;
        }
        let (result, ok) = match code {
            0 => ("The test found no error.", Some(true)),
            1 => ("The test was stopped.", None),
            2 => ("A restart of the disk stopped the test.", None),
            3 => ("The removal of a namespace stopped the test.", None),
            4 => ("An erase of the disk stopped the test.", None),
            5 => ("The test could not finish.", Some(false)),
            6 | 7 => ("The test failed.", Some(false)),
            8 => ("The test stopped for an unknown cause.", None),
            9 => ("A cleanup of the disk stopped the test.", None),
            _ => ("The result is not known.", None),
        };
        let offset = (e[2] & 0x02 != 0).then(|| le(e, 16, 8).saturating_mul(sector));
        t.log.push(TestResult { kind: if kind == 1 { "short" } else { "long" }, result, ok, hours: le(e, 4, 8), offset });
    }
    Some(t)
}
