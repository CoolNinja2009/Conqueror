//! The summary of the health of a disk: the members of DiskHealth (src/plat/plat_disks.h) and the values that only this reader has.
//! The levels mean the same as in src/plat/win/disks_smart.c and src/plat/win/disks.c.
use serde_json::{json, Value};

#[derive(Debug, Clone, Copy, Default, PartialEq, PartialOrd)]
pub enum Level {
    #[default]
    None,
    Good,
    Watch,
    Failing,
}

/// A value that is not known is `None`.
#[derive(Debug, Clone, Default)]
pub struct Health {
    pub level: Level,
    pub reason: String,
    pub detailed: bool,
    pub celsius: Option<u64>,
    pub wear_percent: Option<u64>,
    pub hours: Option<u64>,
    pub bad_sectors: Option<u64>,
    pub media_errors: Option<u64>,
    pub unsafe_stops: Option<u64>,
    pub bytes_written: Option<u64>,
    pub starts: Option<u64>,
    pub bytes_read: Option<u64>,
    pub cable_errors: Option<u64>,
    pub spare_percent: Option<u64>,
    pub life_left_percent: Option<u64>,
}

impl Health {
    /// The first text of the highest level stays.
    pub fn raise(&mut self, level: Level, text: impl Into<String>) {
        if level > self.level {
            self.level = level;
            self.reason = text.into();
        }
    }
    pub fn json(&self) -> Value {
        let level = match self.level {
            Level::None => "none",
            Level::Good => "good",
            Level::Watch => "watch",
            Level::Failing => "failing",
        };
        // a number above 2^53 is not exact in the view
        let n = |v: Option<u64>| v.filter(|v| *v <= 9_007_199_254_740_991);
        json!({
            "level": level, "detailed": self.detailed, "needs_admin": false,
            "celsius": n(self.celsius), "wear_percent": n(self.wear_percent), "hours": n(self.hours),
            "bad_sectors": n(self.bad_sectors), "media_errors": n(self.media_errors), "unsafe_stops": n(self.unsafe_stops),
            "bytes_written": n(self.bytes_written), "reason": self.reason, "starts": n(self.starts), "bytes_read": n(self.bytes_read),
            "cable_errors": n(self.cable_errors), "spare_percent": n(self.spare_percent), "life_left_percent": n(self.life_left_percent),
        })
    }
}

/// One line of the table of values.
#[derive(Debug, Clone, PartialEq)]
pub struct Row {
    pub n: u32,
    pub name: String,
    pub value: Option<u64>,
    pub worst: Option<u64>,
    pub limit: Option<u64>,
    pub raw: Option<u64>,
    pub raw_text: String,
    /// "ok", "watch" or "bad"
    pub state: &'static str,
}

impl Row {
    pub fn plain(n: u32, name: &str, raw: u64, raw_text: String, state: &'static str) -> Row {
        let raw = Some(raw).filter(|v| *v <= 9_007_199_254_740_991);
        Row { n, name: name.into(), value: None, worst: None, limit: None, raw, raw_text, state }
    }
    pub fn json(&self) -> Value {
        json!({"n": self.n, "name": self.name, "value": self.value, "worst": self.worst, "limit": self.limit, "raw": self.raw,
               "raw_text": self.raw_text, "state": self.state})
    }
}

/// One result of a self-test.
#[derive(Debug, Clone, PartialEq)]
pub struct TestResult {
    pub kind: &'static str,
    pub result: &'static str,
    /// None: the test did not come to its end.
    pub ok: Option<bool>,
    pub hours: u64,
    /// The first place that the test could not read, in bytes.
    pub offset: Option<u64>,
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct SelfTest {
    pub supported: bool,
    pub running: bool,
    pub percent_done: Option<u64>,
    pub minutes_short: Option<u64>,
    pub minutes_long: Option<u64>,
    pub log: Vec<TestResult>,
}

/// "1 234 567" without a locale: the view can format `raw` itself.
pub fn size_text(bytes: u64) -> String {
    let units = ["bytes", "KB", "MB", "GB", "TB", "PB"];
    let (mut v, mut u) = (bytes as f64, 0);
    while v >= 1000.0 && u < units.len() - 1 {
        v /= 1000.0;
        u += 1;
    }
    if u == 0 { format!("{bytes} bytes") } else { format!("{v:.1} {}", units[u]) }
}
