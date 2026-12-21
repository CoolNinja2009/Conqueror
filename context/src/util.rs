//! Small helpers: 64-bit hashing, ISO time parsing, percentiles and path handling.

/// Start value of the FNV-1a hash.
pub const FNV_SEED: u64 = 0xcbf2_9ce4_8422_2325;

/// FNV-1a over `data`, continued from `seed`.
pub fn fnv64(seed: u64, data: &[u8]) -> u64 {
    let mut h = seed;
    for b in data {
        h ^= u64::from(*b);
        h = h.wrapping_mul(0x0000_0100_0000_01b3);
    }
    h
}

fn days_from_civil(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let mp = (m + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146_097 + doe - 719_468
}

/// Parse an ISO 8601 time (for example `2026-12-21T10:11:12.345Z`) into milliseconds since 1970.
pub fn iso_to_ms(s: &str) -> Option<i64> {
    let b = s.as_bytes();
    if b.len() < 19 {
        return None;
    }
    let num = |a: usize, n: usize| -> Option<i64> {
        let t = s.get(a..a + n)?;
        if !t.bytes().all(|c| c.is_ascii_digit()) {
            return None;
        }
        t.parse().ok()
    };
    if b[4] != b'-' || b[7] != b'-' || (b[10] != b'T' && b[10] != b' ') || b[13] != b':' || b[16] != b':' {
        return None;
    }
    let (y, mo, d) = (num(0, 4)?, num(5, 2)?, num(8, 2)?);
    let (h, mi, se) = (num(11, 2)?, num(14, 2)?, num(17, 2)?);
    if !(1..=12).contains(&mo) || !(1..=31).contains(&d) || h > 23 || mi > 59 || se > 60 {
        return None;
    }
    let mut pos = 19;
    let mut ms = 0i64;
    if b.get(pos) == Some(&b'.') {
        pos += 1;
        let mut scale = 100;
        while let Some(c) = b.get(pos) {
            if !c.is_ascii_digit() {
                break;
            }
            ms += i64::from(c - b'0') * scale;
            scale /= 10;
            pos += 1;
        }
    }
    let mut offset = 0i64;
    if let Some(&c) = b.get(pos) {
        if c == b'+' || c == b'-' {
            let oh = num(pos + 1, 2)?;
            let om = num(pos + 4, 2).unwrap_or(0);
            offset = (oh * 60 + om) * 60 * 1000;
            if c == b'-' {
                offset = -offset;
            }
        }
    }
    let days = days_from_civil(y, mo, d);
    Some((((days * 24 + h) * 60 + mi) * 60 + se) * 1000 + ms - offset)
}

/// Nearest-rank percentile of a sorted slice. `p` is between 0 and 1.
pub fn percentile(sorted: &[f64], p: f64) -> Option<f64> {
    if sorted.is_empty() {
        return None;
    }
    let rank = (p * sorted.len() as f64).ceil() as usize;
    Some(sorted[rank.clamp(1, sorted.len()) - 1])
}

/// Share `a / b` as a number between 0 and 1. A zero denominator gives 0.
pub fn ratio(a: f64, b: f64) -> f64 {
    if b > 0.0 {
        a / b
    } else {
        0.0
    }
}

/// A key for a path: slashes, lower case.
pub fn norm_path(p: &str) -> String {
    p.replace('\\', "/").to_lowercase()
}

/// Remove the path of a file for `--redact`: a short hash and the extension.
pub fn redact_path(p: &str) -> String {
    let n = norm_path(p);
    let h = fnv64(FNV_SEED, n.as_bytes());
    let name = n.rsplit('/').next().unwrap_or("");
    let ext = match name.rsplit_once('.') {
        Some((_, e)) if !e.is_empty() && e.len() <= 8 && e.bytes().all(|c| c.is_ascii_alphanumeric()) => {
            format!(".{e}")
        }
        _ => String::new(),
    };
    format!("path-{h:016x}{ext}")
}

/// Rounds a float for the report.
pub fn round(x: f64, digits: i32) -> f64 {
    let f = 10f64.powi(digits);
    (x * f).round() / f
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn time_parses() {
        assert_eq!(iso_to_ms("1970-01-01T00:00:00Z"), Some(0));
        assert_eq!(iso_to_ms("1970-01-02T00:00:01.5Z"), Some(86_401_500));
        assert_eq!(iso_to_ms("2026-12-21T10:00:00.000Z").map(|v| v / 1000 % 86_400), Some(36_000));
        assert_eq!(iso_to_ms("1970-01-01T01:00:00+01:00"), Some(0));
        assert_eq!(iso_to_ms("bad"), None);
        assert_eq!(iso_to_ms("2026-13-21T10:00:00Z"), None);
    }

    #[test]
    fn percentile_works() {
        let v = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0];
        assert_eq!(percentile(&v, 0.5), Some(5.0));
        assert_eq!(percentile(&v, 0.9), Some(9.0));
        assert_eq!(percentile(&[], 0.5), None);
    }

    #[test]
    fn redaction_keeps_extension_only() {
        let r = redact_path("C:\\Users\\alice\\secret\\main.c");
        assert!(r.ends_with(".c") && !r.contains("alice") && !r.contains("secret"));
        assert_eq!(r, redact_path("c:/users/alice/secret/main.c"));
    }
}

/// Writes a path as it is, or as a hash when `--redact` is on.
#[derive(Clone, Copy)]
pub struct Redactor {
    pub on: bool,
}

impl Redactor {
    pub fn path(&self, p: &str) -> String {
        if self.on {
            redact_path(p)
        } else {
            p.to_string()
        }
    }
}
