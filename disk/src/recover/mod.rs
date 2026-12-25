//! The recovery of partitions and files: `find_partitions`, `find_files`, `peek` and `recover_files` (`docs/notes/disks-read-protocol.md`).
//! The source is a disk, a partition or an image, and it is open for reading only. Nothing here trusts a number or a name of the source.
use std::sync::Arc;

use serde_json::{json, Map, Value};

use crate::dev::{Dev, Window};
use crate::job::{DiskRef, Fail, Job};

pub mod carve;
pub mod files;
pub mod formats;
pub mod parts;
pub mod patch;
pub mod save;
pub mod volume;

pub type Run = fn(&Job) -> Result<Value, Fail>;

pub fn operation(name: &str) -> Option<Run> {
    Some(match name {
        "find_partitions" => parts::run,
        "find_files" => files::run,
        "peek" => save::peek,
        "recover_files" => save::run,
        _ => return None,
    })
}

/// What a request reads: the disk of the request, or an image.
pub struct Source {
    pub dev: Arc<dyn Dev>,
    /// A disk of the PC. None: an image, or a file in the place of a disk.
    pub disk: Option<DiskRef>,
    /// A text that is the same for each request with this source.
    pub key: String,
}

impl Source {
    pub fn open(job: &Job) -> Result<Source, Fail> {
        if job.args.get("image").is_some_and(|v| !v.is_null()) {
            if job.disk.is_some() {
                return Err(Fail::protocol("The request has a disk and an image."));
            }
            let (path, dev) = crate::image::ops::image_dev(job)?;
            return Ok(Source { dev, disk: None, key: path });
        }
        let dev = job.open()?;
        let d = job.disk()?;
        let key = d.image.as_ref().map_or_else(|| format!("{}|{}|{}|{}", d.number, d.path, d.serial, d.size), |i| i.0.clone());
        Ok(Source { dev, disk: Some(d.clone()).filter(|d| d.image.is_none()), key })
    }

    /// The part of the request: `args.part` with `start` and `length`. Missing: all of the source.
    pub fn part(&self, job: &Job) -> Result<(Arc<dyn Dev>, u64, u64), Fail> {
        if job.part.is_some() {
            return Err(Fail::protocol("The part of this request goes into args."));
        }
        let size = self.dev.size();
        let (start, length) = match job.args.get("part") {
            None | Some(Value::Null) => (0, size),
            Some(v) => {
                let o = v.as_object().ok_or_else(|| Fail::protocol("part is not an object."))?;
                if let Some(k) = o.keys().find(|k| !["number", "start", "length"].contains(&k.as_str())) {
                    return Err(Fail::protocol(format!("Unknown member of part: {k}.")));
                }
                let n = |k: &str| o.get(k).and_then(Value::as_u64).ok_or_else(|| Fail::protocol(format!("The {k} of the part is missing.")));
                (n("start")?, n("length")?)
            }
        };
        let sector = u64::from(self.dev.sector().max(1));
        if length == 0 || !start.is_multiple_of(sector) || start.checked_add(length).is_none_or(|e| e > size) {
            return Err(Fail::protocol("The part is not on the disk."));
        }
        Ok((Arc::new(Window::new(self.dev.clone(), start, length)), start, length))
    }
}

pub(crate) fn flag(o: &Map<String, Value>, key: &str) -> Result<bool, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(false),
        Some(v) => v.as_bool().ok_or_else(|| Fail::protocol(format!("{key} is not true or false."))),
    }
}

fn texts(o: &Map<String, Value>, key: &str) -> Result<Option<Vec<String>>, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(None),
        Some(v) => {
            let list = v.as_array().and_then(|a| a.iter().map(|t| t.as_str().map(str::to_string)).collect::<Option<Vec<_>>>());
            Ok(Some(list.ok_or_else(|| Fail::protocol(format!("{key} is not a list of texts.")))?))
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum State {
    Complete,
    Partly,
    Gone,
    Unknown,
}
impl State {
    pub fn name(self) -> &'static str {
        match self {
            State::Complete => "complete",
            State::Partly => "partly",
            State::Gone => "gone",
            State::Unknown => "unknown",
        }
    }
}

/// The groups of file types, as the list of the UI has them.
pub fn kind_of(name: &str) -> &'static str {
    const KINDS: [(&str, &str); 5] = [
        ("pictures", " jpg jpeg jpe png gif webp heic heif avif bmp tif tiff psd dng cr2 cr3 nef arw orf rw2 raf svg ico jxl "),
        ("videos", " mp4 m4v mov mkv avi webm wmv mts m2ts mpg mpeg 3gp flv ts vob "),
        ("sounds", " mp3 flac wav m4a aac ogg opus wma aiff aif mid "),
        ("documents", " pdf doc docx xls xlsx ppt pptx odt ods odp rtf txt md csv epub pages numbers key "),
        ("archives", " zip 7z rar tar gz xz zst bz2 iso cab dmg img tgz "),
    ];
    let Some((_, end)) = name.rsplit_once('.').filter(|(s, e)| !s.is_empty() && !e.is_empty() && e.len() < 12) else { return "other" };
    let end = format!(" {} ", end.to_ascii_lowercase());
    KINDS.iter().find(|(_, l)| l.contains(&end)).map_or("other", |(k, _)| k)
}

/// Which files a request takes. A member that is not there takes all.
#[derive(Debug, Clone, Default)]
pub struct Filter {
    name: String,
    kinds: Option<Vec<String>>,
    states: Option<Vec<String>>,
    min: Option<u64>,
    max: Option<u64>,
    after: Option<i64>,
    before: Option<i64>,
}

impl Filter {
    pub fn read(v: Option<&Value>) -> Result<Filter, Fail> {
        let Some(v) = v.filter(|v| !v.is_null()) else { return Ok(Filter::default()) };
        let o = v.as_object().ok_or_else(|| Fail::protocol("The filter is not an object."))?;
        const KNOWN: [&str; 7] = ["name", "kinds", "states", "min", "max", "after", "before"];
        if let Some(k) = o.keys().find(|k| !KNOWN.contains(&k.as_str())) {
            return Err(Fail::protocol(format!("Unknown member of the filter: {k}.")));
        }
        let whole = |k: &str| match o.get(k) {
            None | Some(Value::Null) => Ok(None),
            Some(v) => v.as_i64().map(Some).ok_or_else(|| Fail::protocol(format!("{k} is not a whole number."))),
        };
        let size = |k: &str| whole(k)?.map(|n| u64::try_from(n).map_err(|_| Fail::protocol(format!("{k} is below 0.")))).transpose();
        let name = match o.get("name") {
            None | Some(Value::Null) => String::new(),
            Some(v) => v.as_str().filter(|s| s.len() <= 1000).ok_or_else(|| Fail::protocol("name is not a text."))?.to_lowercase(),
        };
        let check = |k: &str, known: &[&str]| -> Result<Option<Vec<String>>, Fail> {
            let list = texts(o, k)?;
            match list.iter().flatten().find(|t| !known.contains(&t.as_str())) {
                Some(t) => Err(Fail::protocol(format!("Unknown text in {k}: {t}."))),
                None => Ok(list),
            }
        };
        Ok(Filter {
            name,
            kinds: check("kinds", &["pictures", "videos", "sounds", "documents", "archives", "other"])?,
            states: check("states", &["complete", "partly", "gone", "unknown"])?,
            min: size("min")?,
            max: size("max")?,
            after: whole("after")?,
            before: whole("before")?,
        })
    }

    pub fn takes(&self, i: &files::Item) -> bool {
        let has = |l: &Option<Vec<String>>, t: &str| l.as_ref().is_none_or(|l| l.iter().any(|x| x == t));
        has(&self.states, i.state.name())
            && has(&self.kinds, kind_of(&i.name))
            && self.min.is_none_or(|n| i.entry.size >= n)
            && self.max.is_none_or(|n| i.entry.size <= n)
            && (self.after.is_none() && self.before.is_none() || i.entry.modified.is_some_and(|t| self.after.is_none_or(|a| t.saturating_mul(1000) >= a) && self.before.is_none_or(|b| t.saturating_mul(1000) < b)))
            && (self.name.is_empty() || fits(&self.name, &i.name.to_lowercase()))
    }
}

/// `*` and `?` as in a search. A text without them can be at any place of the name.
fn fits(pattern: &str, name: &str) -> bool {
    if !pattern.contains(['*', '?']) {
        return name.contains(pattern);
    }
    let (p, n): (Vec<char>, Vec<char>) = (pattern.chars().collect(), name.chars().collect());
    let (mut i, mut j, mut star, mut back) = (0, 0, None, 0);
    while j < n.len() {
        if i < p.len() && p[i] == '*' {
            (star, back) = (Some(i), j);
            i += 1;
        } else if i < p.len() && (p[i] == '?' || p[i] == n[j]) {
            i += 1;
            j += 1;
        } else if let Some(s) = star {
            back += 1;
            (i, j) = (s + 1, back);
        } else {
            return false;
        }
    }
    p[i..].iter().all(|c| *c == '*')
}

pub fn base64(b: &[u8]) -> String {
    const SET: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(b.len().div_ceil(3) * 4);
    for c in b.chunks(3) {
        let n = u32::from(c[0]) << 16 | u32::from(c.get(1).copied().unwrap_or(0)) << 8 | u32::from(c.get(2).copied().unwrap_or(0));
        for i in 0..4 {
            out.push(if i > c.len() { '=' } else { char::from(SET[(n >> (18 - i * 6) & 63) as usize]) });
        }
    }
    out
}

/// Collects files into rows: at most 200 files and about 40 KB in one line.
pub struct Rows<'a> {
    job: &'a Job,
    list: Vec<Value>,
    bytes: usize,
    pub count: u64,
}
impl<'a> Rows<'a> {
    pub fn new(job: &'a Job) -> Rows<'a> {
        Rows { job, list: Vec::new(), bytes: 0, count: 0 }
    }
    pub fn add(&mut self, v: Value) {
        let n = v.to_string().len() + 1;
        if self.list.len() >= 200 || self.bytes + n > 40_000 {
            self.send();
        }
        self.bytes += n;
        self.count += 1;
        self.list.push(v);
    }
    pub fn send(&mut self) {
        if !self.list.is_empty() {
            self.bytes = 0;
            self.job.row(json!({"files": std::mem::take(&mut self.list)}));
        }
    }
}
