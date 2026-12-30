//! Paths, names, masks and the codes of failures.
use std::io;
use std::path::{Path, PathBuf};

use serde_json::Value;

use crate::job::Fail;
use crate::sys::copy::{self as sys, Kind, Volume};

/// The code of a failure of an item, from an error of the system.
pub fn code_of(e: &io::Error) -> &'static str {
    let raw = e.raw_os_error().unwrap_or(0);
    #[cfg(windows)]
    let known = match raw {
        32 | 33 => Some("in_use"),
        5 | 19 | 1314 => Some("denied"),
        112 | 39 | 1295 => Some("full"),
        23 | 27 | 30 | 1117 => Some("damaged"),
        123 | 161 | 206 => Some("name"),
        223 => Some("too_large"),
        2 | 3 | 15 | 21 | 53 | 55 | 64 | 67 | 433 | 1006 | 1167 => Some("gone"),
        _ => None,
    };
    #[cfg(unix)]
    let known = match raw {
        libc::EBUSY | libc::ETXTBSY => Some("in_use"),
        libc::EACCES | libc::EPERM | libc::EROFS => Some("denied"),
        libc::ENOSPC | libc::EDQUOT => Some("full"),
        libc::EIO | libc::EBADMSG | libc::EUCLEAN => Some("damaged"),
        libc::ENAMETOOLONG | libc::EILSEQ => Some("name"),
        libc::EFBIG => Some("too_large"),
        libc::ENOENT | libc::ENODEV | libc::ENXIO | libc::ESTALE | libc::ENOTCONN | libc::ESHUTDOWN => Some("gone"),
        _ => None,
    };
    known.unwrap_or(match e.kind() {
        io::ErrorKind::PermissionDenied => "denied",
        io::ErrorKind::NotFound => "gone",
        io::ErrorKind::AlreadyExists => "changed",
        io::ErrorKind::UnexpectedEof => "changed",
        _ => "io",
    })
}

/// The sentence for a person. `doing`: "read" or "write".
pub fn text_of(code: &str, doing: &str, e: &io::Error) -> String {
    match code {
        "in_use" => "A program uses this file.".into(),
        "denied" => format!("You don't have permission to {doing} this."),
        "full" => "The disk is full.".into(),
        "damaged" => format!("The system can't {doing} this part of the file."),
        "different" => "The copy is different from the source.".into(),
        "changed" => "This changed while Conqueror worked with it.".into(),
        "name" => "The target doesn't permit this name.".into(),
        "taken" => "Another kind of item has this name in the target.".into(),
        "too_large" => "The file is too large for the target.".into(),
        "gone" => "The file or its drive is no longer there.".into(),
        _ => format!("The system can't {doing} this: {e}"),
    }
}

pub fn fail_of(e: &io::Error, doing: &str) -> Fail {
    let code = code_of(e);
    Fail::new(code, text_of(code, doing, e))
}
pub fn fail(code: &'static str) -> Fail {
    Fail::new(code, text_of(code, "write", &io::Error::other("")))
}

/// One name of a relative path from a plan or a hash file. It can't leave its folder and it can't name a stream.
pub fn name_safe(n: &str) -> bool {
    let bad = |c: char| c == '/' || c == '\0' || (cfg!(windows) && (c < ' ' || "\\<>:\"|?*".contains(c)));
    !n.is_empty() && n != "." && n != ".." && !n.chars().any(bad)
}

/// The file system of the target permits this name.
pub fn name_ok(n: &str, v: &Volume) -> bool {
    name_safe(n) && (!v.plain_names || (!n.chars().any(|c| c < ' ' || "\\<>:\"|?*".contains(c)) && !n.ends_with('.') && !n.ends_with(' ')))
}

/// The path `rel` (with `/`) below `root`. Each folder of it must be a real folder: never a link. `make` creates missing ones.
/// The last name is not examined.
pub fn safe_path(root: &Path, rel: &str, make: bool) -> Result<PathBuf, Fail> {
    let names: Vec<&str> = rel.split('/').collect();
    if names.iter().any(|n| !name_safe(n)) {
        return Err(Fail::new("name", "The path is not valid."));
    }
    let mut at = root.to_path_buf();
    for (i, n) in names.iter().enumerate() {
        at.push(n);
        if i + 1 == names.len() {
            break;
        }
        folder_at(&at, make)?;
    }
    Ok(at)
}

/// Proves that `at` is a real folder, or creates it.
pub fn folder_at(at: &Path, make: bool) -> Result<(), Fail> {
    for _ in 0..2 {
        match sys::stat(at) {
            Ok(i) if i.kind == Kind::Folder && sys::named(at) => return Ok(()),
            // the short name of another folder: nothing goes into that one
            Ok(i) if i.kind == Kind::Folder => return Err(Fail::new("name", "Another item has this short name.")),
            Ok(_) => return Err(Fail::new("changed", "A link or a file is where a folder must be.")),
            Err(e) if e.kind() == io::ErrorKind::NotFound && make => match std::fs::create_dir(at) {
                Ok(()) => return Ok(()),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
                Err(e) => return Err(fail_of(&e, "write")),
            },
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(e) => return Err(fail_of(&e, "write")),
        }
    }
    Err(fail("changed"))
}

/// The folder of a target, made when it is not there.
pub fn ensure_folder(root: &Path, rel: &str) -> Result<PathBuf, Fail> {
    let p = safe_path(root, rel, true)?;
    folder_at(&p, true)?;
    Ok(p)
}

/// "name.ext" as "name (2).ext".
pub fn numbered(name: &str, n: u32) -> String {
    let dot = name.rfind('.').filter(|d| *d > 0).unwrap_or(name.len());
    format!("{} ({n}){}", &name[..dot], &name[dot..])
}
/// "name.ext" as "name (damaged).ext".
pub fn marked(name: &str, mark: &str) -> String {
    let dot = name.rfind('.').filter(|d| *d > 0).unwrap_or(name.len());
    format!("{}{mark}{}", &name[..dot], &name[dot..])
}

pub fn join_rel(folder: &str, name: &str) -> String {
    if folder.is_empty() { name.into() } else { format!("{folder}/{name}") }
}

/// The form of a path for comparisons on a target. The German sharp s and "SS" are the same here, so two names can only look too much alike.
pub fn folded(s: &str, folds: bool) -> String {
    if folds { s.to_uppercase() } else { s.into() }
}
/// The form of a name that decides if two items need two names: one character stays one character, as in the file systems.
pub fn folded_exact(s: &str, folds: bool) -> String {
    if !folds {
        return s.into();
    }
    let up = |c: char| {
        let mut u = c.to_uppercase();
        match c {
            // Greek letters with a small iota: their large form is two characters, but NTFS has one character for it
            '\u{1f80}'..='\u{1faf}' => char::from_u32(c as u32 | 8).unwrap_or(c),
            '\u{1fb3}' | '\u{1fc3}' | '\u{1ff3}' => char::from_u32(c as u32 + 9).unwrap_or(c),
            _ if u.len() == 1 => u.next().unwrap_or(c),
            _ => c,
        }
    };
    s.chars().map(up).collect()
}

/// `*` and `?`, without case.
pub fn mask_matches(mask: &str, text: &str) -> bool {
    let m: Vec<char> = mask.to_lowercase().chars().collect();
    let t: Vec<char> = text.to_lowercase().chars().collect();
    let (mut i, mut j, mut star) = (0, 0, None);
    while j < t.len() {
        if i < m.len() && m[i] == '*' {
            star = Some((i, j));
            i += 1;
        } else if i < m.len() && (m[i] == '?' || m[i] == t[j]) {
            i += 1;
            j += 1;
        } else if let Some((s, from)) = star {
            i = s + 1;
            j = from + 1;
            star = Some((s, from + 1));
        } else {
            return false;
        }
    }
    m[i..].iter().all(|c| *c == '*')
}

/// Cuts long texts, so one line of the protocol stays short.
pub fn clip(mut v: Value) -> Value {
    match &mut v {
        Value::String(s) if s.len() > 8000 => {
            let mut at = 8000;
            while !s.is_char_boundary(at) {
                at -= 1;
            }
            s.truncate(at);
            s.push_str("...");
        }
        Value::Array(a) => {
            a.truncate(40);
            a.iter_mut().for_each(|x| *x = clip(x.take()));
        }
        Value::Object(o) => o.values_mut().for_each(|x| *x = clip(x.take())),
        _ => {}
    }
    v
}

pub fn now_ms() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as u64)
}

/// The mark of the volume of a source: a folder has its own, a file and a link have the one of their folder. None: the system
/// does not tell it. `seen` keeps the answers, because a selection has many files of one folder.
pub fn source_volume(path: &Path, folder: bool, seen: &mut std::collections::HashMap<PathBuf, Option<(u64, bool)>>) -> Option<(u64, bool)> {
    let at = if folder { path } else { path.parent().unwrap_or(path) };
    *seen.entry(at.to_path_buf()).or_insert_with(|| sys::volume(at).ok().map(|v| (v.serial, v.stable_ids)))
}

/// The place for a file that must go to `path`. When the name is the short name of another file, the file gets the next free
/// name. A numbered file with this size and time counts as free: an earlier run can have made it.
pub fn own_name(path: PathBuf, size: u64, mtime: i64, step: i64) -> Result<PathBuf, Fail> {
    if sys::stat(&path).is_err() || sys::named(&path) {
        return Ok(path);
    }
    let name = path.file_name().and_then(|n| n.to_str()).ok_or_else(|| fail("name"))?.to_string();
    for k in 2..1000 {
        let next = path.with_file_name(numbered(&name, k));
        match sys::stat(&next) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(next),
            Err(e) => return Err(fail_of(&e, "write")),
            Ok(i) if sys::named(&next) && i.kind != Kind::Folder && i.size == size && i.mtime.abs_diff(mtime) < step.max(1) as u64 => return Ok(next),
            Ok(_) => {}
        }
    }
    Err(fail("name"))
}

/// The path below the target of `rel`, when `path` took another name.
pub fn renamed(rel: &str, path: &Path) -> String {
    let name = path.file_name().and_then(|n| n.to_str()).unwrap_or_default();
    let folder = rel.rsplit_once('/').map_or("", |x| x.0);
    if rel.rsplit('/').next() == Some(name) { String::new() } else { join_rel(folder, name) }
}

/// `.cq-<job>-<n>.<end>` in the folder of `beside`.
pub fn beside(path: &Path, job: &str, n: u32, end: &str) -> PathBuf {
    path.with_file_name(format!(".cq-{job}-{n}.{end}"))
}
/// A name of a part file of any job.
pub fn is_part(name: &str) -> bool {
    name.starts_with(".cq-") && name.ends_with(".part")
}
