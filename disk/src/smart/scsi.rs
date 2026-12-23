//! SCSI and SAS disks: the log pages. All functions here are pure.
use super::health::{size_text, Health, Level, Row, SelfTest, TestResult};

fn be(b: &[u8]) -> u64 {
    // a longer counter keeps its low 8 bytes, or the largest number
    let cut = b.len().saturating_sub(8);
    if b[..cut].iter().any(|c| *c != 0) {
        return u64::MAX;
    }
    b[cut..].iter().fold(0, |a, c| a << 8 | u64::from(*c))
}

/// The parameters of a log page: code and data. A cut parameter ends the list.
pub fn parameters(page: &[u8], want: u8) -> Vec<(u16, &[u8])> {
    let mut list = Vec::new();
    if page.len() < 4 || page[0] & 0x3F != want {
        return list;
    }
    let end = page.len().min(4 + usize::from(u16::from_be_bytes([page[2], page[3]])));
    let mut at = 4;
    while at + 4 <= end {
        let len = usize::from(page[at + 3]);
        if at + 4 + len > end {
            break;
        }
        list.push((u16::from_be_bytes([page[at], page[at + 1]]), &page[at + 4..at + 4 + len]));
        at += 4 + len;
    }
    list
}

/// The pages of a disk. An empty page: the disk does not have it.
#[derive(Debug, Default)]
pub struct Pages {
    pub write_errors: Vec<u8>,
    pub read_errors: Vec<u8>,
    pub verify_errors: Vec<u8>,
    pub temperature: Vec<u8>,
    pub start_stop: Vec<u8>,
    pub endurance: Vec<u8>,
    pub background: Vec<u8>,
    pub exceptions: Vec<u8>,
    /// The number of entries in the list of defects that grew after the factory.
    pub grown_defects: Option<u64>,
}

/// The header of READ DEFECT DATA (10).
pub fn defect_count(b: &[u8]) -> Option<u64> {
    if b.len() < 4 || b[1] & 0x08 == 0 {
        return None;
    }
    let size = if b[1] & 0x07 == 0 { 4 } else { 8 };
    Some(u64::from(u16::from_be_bytes([b[2], b[3]])) / size)
}

pub fn health(p: &Pages) -> Option<(Health, Vec<Row>)> {
    let mut h = Health { level: Level::Good, detailed: true, ..Health::default() };
    let mut rows: Vec<Row> = Vec::new();
    let mut row = |name: &str, v: u64, text: String, state: &'static str| rows.push(Row::plain(rows.len() as u32 + 1, name, v, text, state));

    if let Some((_, d)) = parameters(&p.temperature, 0x0D).iter().find(|x| x.0 == 0) {
        if let Some(c) = d.get(1).filter(|c| **c < 0xFF) {
            h.celsius = Some(u64::from(*c));
            row("Temperature", u64::from(*c), format!("{c} °C"), "ok");
        }
    }
    let mut uncorrected: Option<u64> = None;
    for (label, page, code) in [("read", &p.read_errors, 3u8), ("write", &p.write_errors, 2), ("verify", &p.verify_errors, 5)] {
        for (param, d) in parameters(page, code) {
            let v = be(d);
            match param {
                3 => row(&format!("Corrected errors, {label}"), v, v.to_string(), "ok"),
                5 => {
                    row(&format!("Data processed, {label}"), v, size_text(v), "ok");
                    if label == "read" {
                        h.bytes_read = Some(v);
                    } else if label == "write" {
                        h.bytes_written = Some(v);
                    }
                }
                6 => {
                    row(&format!("Uncorrected errors, {label}"), v, v.to_string(), if v > 0 { "watch" } else { "ok" });
                    uncorrected = Some(uncorrected.unwrap_or(0).saturating_add(v));
                }
                _ => {}
            }
        }
    }
    h.media_errors = uncorrected;
    for (param, d) in parameters(&p.start_stop, 0x0E) {
        let v = be(d);
        match param {
            3 => row("Start and stop count, design limit", v, v.to_string(), "ok"),
            4 => {
                h.starts = Some(v);
                row("Start and stop count", v, v.to_string(), "ok");
            }
            6 => row("Head load and unload count", v, v.to_string(), "ok"),
            _ => {}
        }
    }
    for (param, d) in parameters(&p.background, 0x15) {
        if param == 0 && d.len() >= 4 {
            let hours = be(&d[..4]) / 60;
            h.hours = Some(hours);
            row("Hours powered on", hours, format!("{hours} hours"), "ok");
        }
    }
    for (param, d) in parameters(&p.endurance, 0x11) {
        if param == 1 && d.len() >= 4 {
            let used = u64::from(d[3]);
            h.wear_percent = Some(used);
            h.life_left_percent = Some(100u64.saturating_sub(used));
            row("Planned life used", used, format!("{used} %"), if used >= 90 { "watch" } else { "ok" });
        }
    }
    if let Some(n) = p.grown_defects {
        h.bad_sectors = Some(n);
        row("Defects found after the factory", n, n.to_string(), if n > 0 { "watch" } else { "ok" });
    }
    if let Some((_, d)) = parameters(&p.exceptions, 0x2F).iter().find(|x| x.0 == 0) {
        if d.len() >= 2 {
            // 5Dh: "failure prediction threshold exceeded". FFh in the qualifier is a test of the disk.
            if d[0] == 0x5D && d[1] != 0xFF {
                h.raise(Level::Failing, "The disk reports that it will fail soon.");
            } else if d[0] == 0x0B {
                h.raise(Level::Watch, "The disk reports a warning.");
            }
            if h.celsius.is_none() {
                h.celsius = d.get(2).filter(|c| **c > 0 && **c < 0xFF).map(|c| u64::from(*c));
            }
        }
    }
    if h.media_errors.is_some_and(|n| n > 0) {
        h.raise(Level::Watch, "The disk had errors that it could not correct.");
    }
    if let Some(n) = h.bad_sectors.filter(|n| *n > 0) {
        h.raise(Level::Watch, format!("The disk replaced {n} bad sectors."));
    }
    if h.wear_percent.is_some_and(|w| w >= 90) {
        h.raise(Level::Watch, "The disk is near the end of its planned life.");
    }
    (!rows.is_empty() || h.level > Level::Good).then_some((h, rows))
}

/// The self-test results page (10h). The newest result is first.
pub fn selftest_log(page: &[u8], sector: u64) -> SelfTest {
    let mut t = SelfTest { supported: true, ..SelfTest::default() };
    for (_, d) in parameters(page, 0x10) {
        if d.len() < 16 || d.iter().all(|c| *c == 0) {
            continue;
        }
        let kind = match d[0] >> 5 {
            1 | 5 => "short",
            2 | 6 => "long",
            _ => "other",
        };
        let (result, ok) = match d[0] & 0x0F {
            0 => ("The test found no error.", Some(true)),
            1 | 2 => ("The test was stopped.", None),
            3 => ("The test could not finish.", Some(false)),
            4..=7 => ("The test failed.", Some(false)),
            15 => {
                t.running = true;
                ("The test is in work.", None)
            }
            _ => ("The result is not known.", None),
        };
        let lba = be(&d[4..12]);
        let offset = (lba != u64::MAX).then(|| lba.saturating_mul(sector));
        t.log.push(TestResult { kind, result, ok, hours: be(&d[2..4]), offset: offset.filter(|_| ok == Some(false)) });
    }
    t
}

/// The percent of a self-test from the sense data of REQUEST SENSE: "not ready, self-test in progress".
pub fn progress(sense: &[u8]) -> Option<u64> {
    if sense.len() < 18 || sense[0] & 0x7E != 0x70 || sense[12] != 0x04 || sense[13] != 0x09 || sense[15] & 0x80 == 0 {
        return None;
    }
    Some(u64::from(u16::from_be_bytes([sense[16], sense[17]])) * 100 / 65536)
}
