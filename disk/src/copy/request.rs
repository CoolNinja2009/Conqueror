//! The request of a plan.
use serde_json::{Map, Value};

use super::hash::Algo;
use super::util::mask_matches;
use crate::job::Fail;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    Copy,
    Move,
    Changes,
    Mirror,
    Card,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Check {
    None,
    Write,
    ReadBack,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Conflict {
    Skip,
    Replace,
    Newer,
    Different,
    KeepBoth,
}

#[derive(Debug, Clone)]
pub struct Request {
    pub title: String,
    pub sources: Vec<String>,
    pub targets: Vec<String>,
    pub mode: Mode,
    pub check: Check,
    pub algorithm: Algo,
    pub hash_file: bool,
    pub conflict: Conflict,
    pub fill: bool,
    pub permissions: bool,
    pub include: Vec<String>,
    pub exclude: Vec<String>,
    pub min_size: Option<u64>,
    pub max_size: Option<u64>,
    pub after: Option<i64>,
    pub before: Option<i64>,
    pub card_folders: String,
}

const MEMBERS: [&str; 18] = ["title", "sources", "targets", "mode", "check", "algorithm", "hash_file", "conflict", "damaged", "permissions",
    "include", "exclude", "min_size", "max_size", "after", "before", "card_folders", "eject"];

impl Request {
    pub fn parse(o: &Map<String, Value>) -> Result<Request, Fail> {
        if let Some(k) = o.keys().find(|k| !MEMBERS.contains(&k.as_str())) {
            return Err(Fail::protocol(format!("Unknown argument: {k}.")));
        }
        let get = |k: &str| o.get(k).filter(|v| !v.is_null());
        let wrong = |k: &str| Fail::protocol(format!("{k} is not valid."));
        let text = |k: &str, d: &'static str| -> Result<String, Fail> {
            get(k).map_or(Ok(d.to_string()), |v| v.as_str().filter(|s| !s.contains('\0')).map(str::to_string).ok_or_else(|| wrong(k)))
        };
        let list = |k: &str| -> Result<Vec<String>, Fail> {
            let Some(v) = get(k) else { return Ok(Vec::new()) };
            let all = v.as_array().ok_or_else(|| wrong(k))?;
            all.iter().map(|x| x.as_str().filter(|s| !s.contains('\0')).map(str::to_string).ok_or_else(|| wrong(k))).collect()
        };
        let flag = |k: &str| get(k).map_or(Ok(false), |v| v.as_bool().ok_or_else(|| wrong(k)));
        let size = |k: &str| get(k).map(|v| v.as_u64().ok_or_else(|| wrong(k))).transpose();
        let time = |k: &str| get(k).map(|v| v.as_i64().ok_or_else(|| wrong(k))).transpose();
        let mode = match text("mode", "copy")?.as_str() {
            "copy" => Mode::Copy,
            "move" => Mode::Move,
            "changes" => Mode::Changes,
            "mirror" => Mode::Mirror,
            "card" => Mode::Card,
            _ => return Err(wrong("mode")),
        };
        let mut check = match text("check", "read_back")?.as_str() {
            "none" => Check::None,
            "write" => Check::Write,
            "read_back" => Check::ReadBack,
            _ => return Err(wrong("check")),
        };
        // a move removes files, so it always has the full check
        if mode == Mode::Move {
            check = Check::ReadBack;
        }
        // "only the changes" has no sense when a changed file stays as it is
        // two cards have the same names for different pictures
        let update = match mode {
            Mode::Changes | Mode::Mirror => "replace",
            Mode::Card => "keep_both",
            _ => "skip",
        };
        let conflict = match text("conflict", update)?.as_str() {
            "skip" => Conflict::Skip,
            "replace" => Conflict::Replace,
            "newer" => Conflict::Newer,
            "different" => Conflict::Different,
            "keep_both" => Conflict::KeepBoth,
            _ => return Err(wrong("conflict")),
        };
        let fill = match text("damaged", "skip")?.as_str() {
            "skip" => false,
            "fill" => true,
            _ => return Err(wrong("damaged")),
        };
        // Conqueror ejects; the plan only keeps the value
        flag("eject")?;
        let r = Request {
            title: text("title", "")?,
            sources: list("sources")?,
            targets: list("targets")?,
            mode,
            check,
            algorithm: Algo::parse(&text("algorithm", "sha256")?).ok_or_else(|| wrong("algorithm"))?,
            hash_file: flag("hash_file")?,
            conflict,
            fill,
            permissions: flag("permissions")?,
            include: list("include")?,
            exclude: list("exclude")?,
            min_size: size("min_size")?,
            max_size: size("max_size")?,
            after: time("after")?,
            before: time("before")?,
            card_folders: text("card_folders", "{yyyy}-{mm}-{dd}")?,
        };
        if r.sources.is_empty() || r.targets.is_empty() || r.targets.len() > 8 {
            return Err(Fail::protocol("A copy needs sources and 1 to 8 targets."));
        }
        Ok(r)
    }

    /// A filter that looks at files only is in use, so a folder without files has no reason to come along.
    pub fn file_filters(&self) -> bool {
        !self.include.is_empty() || self.min_size.is_some() || self.max_size.is_some() || self.after.is_some() || self.before.is_some()
    }

    /// The exclude masks leave out this item. `rel`: the path below the source, with `/`.
    pub fn excluded(&self, rel: &str, folder: bool) -> bool {
        self.exclude.iter().any(|m| {
            let (m, only_folders) = match m.strip_suffix(['/', '\\']) {
                Some(m) => (m, true),
                None => (m.as_str(), false),
            };
            (folder || !only_folders) && mask_of(m, rel)
        })
    }

    /// The other filters for a file. `mtime` in nanoseconds; a link has no size.
    pub fn wanted(&self, rel: &str, size: Option<u64>, mtime: i64) -> bool {
        let ms = mtime.div_euclid(1_000_000);
        (self.include.is_empty() || self.include.iter().any(|m| mask_of(m, rel)))
            && size.is_none_or(|s| self.min_size.is_none_or(|m| s >= m) && self.max_size.is_none_or(|m| s <= m))
            && self.after.is_none_or(|a| ms >= a)
            && self.before.is_none_or(|b| ms <= b)
    }
}

/// A mask with `/` is for the path, another one for the name.
fn mask_of(mask: &str, rel: &str) -> bool {
    let mask = mask.replace('\\', "/");
    if mask.contains('/') { mask_matches(&mask, rel) } else { mask_matches(&mask, rel.rsplit('/').next().unwrap_or(rel)) }
}
