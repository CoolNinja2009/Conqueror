//! `events`: the entries of the system log about one disk. It needs no rights.
use serde_json::{json, Value};

use crate::job::{Fail, Job};

const MOST: usize = 500;
const TEXT: usize = 400;

#[derive(Debug, Clone, PartialEq)]
pub struct Event {
    /// Unix seconds.
    pub time: i64,
    /// "error", "warning" or "info"
    pub level: &'static str,
    pub source: String,
    pub code: u32,
    pub text: String,
}

/// One line of at most 400 characters.
pub fn cut(text: &str) -> String {
    let one: String = text.split_whitespace().collect::<Vec<_>>().join(" ");
    if one.chars().count() <= TEXT { one } else { one.chars().take(TEXT - 3).chain("...".chars()).collect() }
}

/// True when `name` is in `text`, and no letter or digit continues it. The case of the letters does not matter.
pub fn names(text: &str, name: &str) -> bool {
    let (text, name) = (text.to_ascii_lowercase(), name.to_ascii_lowercase());
    !name.is_empty()
        && text.match_indices(&name).any(|(at, m)| {
            let free = |c: Option<char>| c.is_none_or(|c| !c.is_ascii_alphanumeric());
            let starts = !name.starts_with(|c: char| c.is_ascii_alphanumeric()) || free(text[..at].chars().next_back());
            starts && free(text[at + m.len()..].chars().next())
        })
}

/// "2026-01-02T10:20:30.1234567Z" in Unix seconds.
pub fn unix_time(s: &str) -> Option<i64> {
    let n = |a: usize, b: usize| s.get(a..b)?.parse::<i64>().ok();
    let (y, m, d) = (n(0, 4)?, n(5, 7)?, n(8, 10)?);
    if !(1..=12).contains(&m) || !(1..=31).contains(&d) {
        return None;
    }
    // the days from 1970-01-01, with a year that starts in March
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y.rem_euclid(400);
    let doy = (153 * ((m + 9) % 12) + 2) / 5 + d - 1;
    let days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    Some(days * 86400 + n(11, 13)? * 3600 + n(14, 16)? * 60 + n(17, 19)?)
}

fn unescape(s: &str) -> String {
    s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&apos;", "'").replace("&amp;", "&")
}

/// The XML of one Windows event, as EvtRender gives it.
#[derive(Debug, Default, PartialEq)]
pub struct Record {
    pub source: String,
    pub code: u32,
    pub level: u8,
    pub time: i64,
    /// The data members: name (can be empty) and value.
    pub data: Vec<(String, String)>,
}

/// The text of an attribute in a tag.
fn attribute<'a>(tag: &'a str, name: &str) -> Option<&'a str> {
    let at = tag.find(&format!("{name}="))? + name.len() + 1;
    let quote = tag[at..].chars().next().filter(|c| *c == '\'' || *c == '"')?;
    tag[at + 1..].split(quote).next()
}

/// Each element `<name ...>text</name>`: its tag and its text.
fn elements<'a>(xml: &'a str, name: &str) -> Vec<(&'a str, &'a str)> {
    let open = format!("<{name}");
    let close = format!("</{name}>");
    let mut list = Vec::new();
    let mut rest = xml;
    while let Some(at) = rest.find(&open) {
        let after = &rest[at + open.len()..];
        rest = after;
        if !after.starts_with([' ', '>', '/']) {
            continue;
        }
        let Some(end) = after.find('>') else { break };
        let tag = &after[..end];
        let body = &after[end + 1..];
        if tag.ends_with('/') {
            list.push((tag, ""));
            rest = body;
        } else {
            let Some(stop) = body.find(&close) else { break };
            list.push((tag, &body[..stop]));
            rest = &body[stop + close.len()..];
        }
    }
    list
}

pub fn record(xml: &str) -> Option<Record> {
    let first = |name| elements(xml, name).into_iter().next();
    let source = attribute(first("Provider")?.0, "Name")?.to_string();
    let data = elements(xml, "Data").into_iter().map(|(t, v)| (attribute(t, "Name").unwrap_or("").to_string(), unescape(v))).collect();
    Some(Record {
        source,
        code: first("EventID")?.1.trim().parse().ok()?,
        level: first("Level").and_then(|l| l.1.trim().parse().ok()).unwrap_or(4),
        time: unix_time(attribute(first("TimeCreated")?.0, "SystemTime")?)?,
        data,
    })
}

/// The names under which the system log speaks of one disk.
#[derive(Debug, Default)]
pub struct DiskNames {
    pub number: i64,
    /// "\Device\HarddiskVolume3", "C:" and the names of the volumes.
    pub volumes: Vec<String>,
}

impl DiskNames {
    /// True when the event is about this disk. `message` can be empty.
    pub fn matches(&self, r: &Record, message: &str) -> bool {
        let disk = format!("\\Device\\Harddisk{}", self.number);
        let by_number = r.data.iter().any(|(name, v)| {
            names(v, &disk) || (matches!(name.as_str(), "DiskNumber" | "DiskNo") && v.trim().parse() == Ok(self.number))
        });
        // event 153 of "disk" writes "Disk 1 (PDO name: ...)" in its text
        by_number
            || names(message, &disk)
            || (r.source.eq_ignore_ascii_case("disk") && names(message, &format!("Disk {}", self.number)))
            || self.volumes.iter().any(|v| r.data.iter().any(|d| names(&d.1, v)) || names(message, v))
    }
}

/// One line of `journalctl -o json`. None: it is not about one of `devices`.
pub fn journal_line(line: &str, devices: &[String]) -> Option<Event> {
    let v: Value = serde_json::from_str(line).ok()?;
    let text = v.get("MESSAGE")?.as_str()?;
    if !devices.iter().any(|d| names(text, d)) {
        return None;
    }
    let priority = v.get("PRIORITY").and_then(Value::as_str).and_then(|p| p.parse::<u8>().ok()).unwrap_or(6);
    let time = v.get("__REALTIME_TIMESTAMP")?.as_str()?.parse::<i64>().ok()? / 1_000_000;
    let level = match priority {
        0..=3 => "error",
        4 => "warning",
        _ => "info",
    };
    Some(Event { time, level, source: "kernel".into(), code: 0, text: cut(text) })
}

#[cfg(windows)]
mod win {
    use std::collections::HashMap;
    use std::io;
    use std::ptr::{null, null_mut};

    use windows_sys::Win32::Storage::FileSystem::{GetVolumePathNamesForVolumeNameW, QueryDosDeviceW};
    use windows_sys::Win32::System::EventLog::*;

    use super::{DiskNames, Event};
    use crate::job::{DiskRef, Fail, Job};

    const SOURCES: &[&str] = &[
        "disk", "Ntfs", "storahci", "stornvme", "volmgr", "partmgr", "Microsoft-Windows-Ntfs", "iaStorA", "iaStorAC", "iaStorAV", "iaStorAVC",
        "iaStorV", "UASPStor", "USBSTOR",
    ];

    struct Evt(EVT_HANDLE);
    impl Drop for Evt {
        fn drop(&mut self) {
            if self.0 != 0 {
                // SAFETY: this value owns the handle.
                unsafe { EvtClose(self.0) };
            }
        }
    }

    fn wide(s: &str) -> Vec<u16> {
        s.encode_utf16().chain([0]).collect()
    }
    fn until_zero(b: &[u16]) -> String {
        String::from_utf16_lossy(b.split(|c| *c == 0).next().unwrap_or(&[]))
    }

    fn volume_names(number: i64) -> Vec<String> {
        let mut list = Vec::new();
        for v in crate::check::volumes() {
            if !crate::check::extents(&v).iter().any(|e| i64::from(e.0) == number) {
                continue;
            }
            let short = v.trim_start_matches("\\\\?\\").trim_end_matches('\\').to_string();
            let mut b = [0u16; 512];
            // SAFETY: the name ends with 0, and the length of the buffer goes with it.
            if unsafe { QueryDosDeviceW(wide(&short).as_ptr(), b.as_mut_ptr(), b.len() as u32) } != 0 {
                list.push(until_zero(&b));
            }
            let mut n = 0;
            // SAFETY: as above.
            if unsafe { GetVolumePathNamesForVolumeNameW(wide(&v).as_ptr(), b.as_mut_ptr(), b.len() as u32, &mut n) } != 0 {
                let first = until_zero(&b);
                if first.len() == 3 && first.ends_with(":\\") {
                    list.push(first[..2].to_string());
                }
            }
            list.push(short);
        }
        list
    }

    fn render(event: EVT_HANDLE, buf: &mut Vec<u16>) -> Option<String> {
        let (mut used, mut count) = (0u32, 0u32);
        loop {
            // SAFETY: the size of the buffer in bytes goes with it.
            let ok = unsafe {
                EvtRender(0, event, EvtRenderEventXml, (buf.len() * 2) as u32, buf.as_mut_ptr().cast(), &mut used, &mut count)
            };
            if ok != 0 {
                return Some(until_zero(buf));
            }
            if used as usize <= buf.len() * 2 || used > 1 << 20 {
                return None;
            }
            buf.resize((used as usize).div_ceil(2), 0);
        }
    }

    fn message(publisher: &Evt, event: EVT_HANDLE) -> String {
        if publisher.0 == 0 {
            return String::new();
        }
        let mut b = vec![0u16; 4096];
        let mut used = 0;
        // SAFETY: the length of the buffer in characters goes with it. A message that is too long is cut.
        let ok = unsafe {
            EvtFormatMessage(publisher.0, event, 0, 0, null(), EvtFormatMessageEvent, b.len() as u32, b.as_mut_ptr(), &mut used)
        };
        if ok != 0 || used as usize > b.len() { until_zero(&b) } else { String::new() }
    }

    pub(super) fn read(job: &Job, d: &DiskRef, days: u64) -> Result<Vec<Event>, Fail> {
        // the open disk keeps its number until the read ends
        let _disk = crate::sys::open_facts(d)?;
        let names = DiskNames { number: d.number, volumes: volume_names(d.number) };
        let providers = SOURCES.iter().map(|s| format!("@Name='{s}'")).collect::<Vec<_>>().join(" or ");
        let query = format!("*[System[Provider[{providers}] and TimeCreated[timediff(@SystemTime) <= {}]]]", days * 86_400_000);
        // SAFETY: both texts end with 0.
        let results = Evt(unsafe { EvtQuery(0, wide("System").as_ptr(), wide(&query).as_ptr(), EvtQueryChannelPath | EvtQueryReverseDirection) });
        if results.0 == 0 {
            return Err(io::Error::last_os_error().into());
        }
        let mut publishers: HashMap<String, Evt> = HashMap::new();
        let mut buf = vec![0u16; 8192];
        let mut list = Vec::new();
        'all: loop {
            job.alive()?;
            let mut batch = [0 as EVT_HANDLE; 64];
            let mut n = 0;
            // SAFETY: the array has the length that the call gets.
            if unsafe { EvtNext(results.0, batch.len() as u32, batch.as_mut_ptr(), 5000, 0, &mut n) } == 0 {
                break;
            }
            let batch: Vec<Evt> = batch[..n as usize].iter().map(|h| Evt(*h)).collect();
            for event in &batch {
                let Some(r) = render(event.0, &mut buf).and_then(|x| super::record(&x)) else { continue };
                let publisher = publishers.entry(r.source.clone()).or_insert_with(|| {
                    // SAFETY: the text ends with 0.
                    Evt(unsafe { EvtOpenPublisherMetadata(0, wide(&r.source).as_ptr(), null_mut(), 0, 0) })
                });
                let mut text = message(publisher, event.0);
                if !names.matches(&r, &text) {
                    continue;
                }
                if text.is_empty() {
                    text = r.data.iter().map(|d| d.1.as_str()).collect::<Vec<_>>().join(" ");
                }
                let level = match r.level {
                    1 | 2 => "error",
                    3 => "warning",
                    _ => "info",
                };
                list.push(Event { time: r.time, level, source: r.source, code: r.code, text: super::cut(&text) });
                if list.len() == super::MOST {
                    break 'all;
                }
            }
        }
        Ok(list)
    }
}

#[cfg(target_os = "linux")]
mod linux {
    use std::io::{BufRead, BufReader};
    use std::path::Path;
    use std::process::{Command, Stdio};

    use super::Event;
    use crate::job::{DiskRef, Fail, Job};

    pub(super) fn read(job: &Job, d: &DiskRef, days: u64) -> Result<Vec<Event>, Fail> {
        let name = d.path.strip_prefix("/dev/").filter(|n| !n.is_empty() && !n.contains('/') && !n.starts_with('.'));
        let name = name.ok_or_else(|| Fail::protocol("The path of the disk is not valid."))?;
        let mut devices = vec![name.to_string()];
        if let Ok(parts) = std::fs::read_dir(format!("/sys/class/block/{name}")) {
            devices.extend(
                parts
                    .filter_map(Result::ok)
                    .filter(|e| e.path().join("partition").exists())
                    .filter_map(|e| e.file_name().into_string().ok()),
            );
        }
        let journal = ["/usr/bin/journalctl", "/bin/journalctl"].into_iter().find(|p| Path::new(p).is_file());
        let journal = journal.ok_or_else(|| Fail::unsupported("This system has no journal to read."))?;
        let mut child = Command::new(journal)
            .args(["-k", "-r", "-o", "json", "--no-pager", &format!("--since=-{days}d")])
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()?;
        let mut list = Vec::new();
        let mut stopped = Ok(());
        if let Some(out) = child.stdout.take() {
            for line in BufReader::new(out).split(b'\n').map_while(Result::ok) {
                stopped = job.alive();
                if stopped.is_err() || list.len() == super::MOST {
                    break;
                }
                list.extend(super::journal_line(&String::from_utf8_lossy(&line), &devices));
            }
        }
        let _ = child.kill();
        let _ = child.wait();
        stopped.map(|()| list)
    }
}

#[cfg(target_os = "linux")]
use linux::read;
#[cfg(windows)]
use win::read;

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&["days"])?;
    let days = job.num("days", 30)?.clamp(1, 3650);
    let d = job.disk()?;
    let list = if d.image.is_some() { Vec::new() } else { read(job, d, days)? };
    for e in &list {
        job.row(json!({"time": e.time, "level": e.level, "source": e.source, "code": e.code, "text": e.text}));
    }
    Ok(json!({"count": list.len()}))
}
