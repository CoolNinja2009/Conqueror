//! `hash_make` and `hash_check`: a file with the hash of each file of a folder, in the usual form `<hash> *<path>`.
use std::collections::HashSet;
use std::io::{self, BufRead, BufReader, Read};
use std::path::{Path, PathBuf};

use serde_json::{json, Value};

use super::hash::{of_disk, Algo, Stop};
use super::meter::{Abort, Meter};
use super::util::*;
use super::Copier;
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Kind};

const LINES: u64 = 2_000_000;

/// One line of a hash file. A name with a line break or a backslash is written as GNU does it.
pub fn line(hash: &str, path: &str) -> String {
    if path.contains(['\\', '\n', '\r']) {
        let p = path.replace('\\', "\\\\").replace('\n', "\\n").replace('\r', "\\r");
        format!("\\{hash} *{p}\n")
    } else {
        format!("{hash} *{path}\n")
    }
}

fn unescape(s: &str) -> String {
    let mut out = String::new();
    let mut chars = s.chars();
    while let Some(c) = chars.next() {
        if c != '\\' {
            out.push(c);
            continue;
        }
        match chars.next() {
            Some('n') => out.push('\n'),
            Some('r') => out.push('\r'),
            Some(other) => out.push(other),
            None => out.push('\\'),
        }
    }
    out
}

/// The hash and the path of a line, in the GNU form or the BSD form `SHA256 (path) = hash`. None: not a line of a hash file.
pub fn parse(text: &str) -> Option<(Algo, String, String)> {
    let text = text.trim_end_matches(['\r', '\n']);
    let (escaped, text) = match text.strip_prefix('\\') {
        Some(t) => (true, t),
        None => (false, text),
    };
    let path = |p: &str| if escaped { unescape(p) } else { p.to_string() };
    let hex = |h: &str| !h.is_empty() && h.bytes().all(|c| c.is_ascii_hexdigit());
    let by_length = |n: usize| [Algo::Sha256, Algo::Sha1, Algo::Md5, Algo::Xxh64].into_iter().find(|a| a.length() == n);
    if let Some((left, hash)) = text.rsplit_once(") = ") {
        if let Some((name, p)) = left.split_once(" (") {
            // a line in the GNU form can have a file name with these signs
            if let Some(algo) = Algo::parse(&name.to_ascii_lowercase().replace('-', "")) {
                return (hex(hash) && hash.len() == algo.length()).then(|| (algo, hash.to_ascii_lowercase(), path(p)));
            }
        }
    }
    let (hash, rest) = text.split_once(' ')?;
    let rest = rest.strip_prefix(['*', ' ']).unwrap_or(rest);
    let algo = by_length(hash.len())?;
    (hex(hash) && !rest.is_empty()).then(|| (algo, hash.to_ascii_lowercase(), path(rest)))
}

/// All files below a folder, without links: (path with `/`, full path, size).
fn walk(job: &Job, folder: &Path, rel: &str, depth: usize, out: &mut Vec<(String, PathBuf, u64)>, bad: &mut Vec<(String, &'static str)>) -> Result<(), Fail> {
    job.alive()?;
    let list = std::fs::read_dir(folder).and_then(|d| d.map(|e| e.map(|e| e.file_name())).collect::<io::Result<Vec<_>>>());
    let mut names = match list {
        Ok(n) if depth < 200 => n,
        other => {
            bad.push((rel.to_string(), other.err().map_or("name", |e| code_of(&e))));
            return Ok(());
        }
    };
    names.sort();
    for os in names {
        let path = folder.join(&os);
        let Some(name) = os.to_str() else {
            bad.push((join_rel(rel, &os.to_string_lossy()), "name"));
            continue;
        };
        let below = join_rel(rel, name);
        match sys::stat(&path) {
            Ok(i) if i.kind == Kind::Folder => walk(job, &path, &below, depth + 1, out, bad)?,
            Ok(i) if i.kind == Kind::File && !is_part(name) => out.push((below, path, i.size)),
            Ok(_) => {}
            Err(e) => bad.push((below, code_of(&e))),
        }
    }
    Ok(())
}

fn request_path(job: &Job, key: &str) -> Result<PathBuf, Fail> {
    sys::long(job.text(key)?).ok_or_else(|| Fail::protocol(format!("{key} is not an absolute path.")))
}

pub fn make(_: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["folder", "file", "algorithm"])?;
    let folder = request_path(job, "folder")?;
    let file = request_path(job, "file")?;
    let algo = job.args.get("algorithm").map_or(Some("sha256"), Value::as_str).and_then(Algo::parse).ok_or_else(|| Fail::protocol("algorithm is not valid."))?;
    if sys::stat(&file).is_ok() {
        return Err(Fail::new("io", "A file with this name is already there."));
    }
    if !sys::stat(&std::fs::canonicalize(&folder)?).is_ok_and(|i| i.kind == Kind::Folder) {
        return Err(Fail::new("io", "This is not a folder."));
    }
    let (mut all, mut bad) = (Vec::new(), Vec::new());
    walk(job, &folder, "", 0, &mut all, &mut bad)?;
    let mut failed = 0u64;
    for (path, code) in &bad {
        failed += 1;
        job.row(clip(json!({"path": path, "code": code, "text": "The system can't read this."})));
    }
    let mut meter = Meter::new(job, 0);
    meter.phase = "check";
    meter.total = all.iter().map(|f| f.2).sum();
    let (mut text, mut files, mut bytes) = (String::new(), 0u64, 0u64);
    for (rel, path, size) in &all {
        meter.file = rel.clone();
        let base = meter.done;
        let mut tick = |n: u64| {
            meter.add(n);
            job.alive()
        };
        match of_disk(path, algo, &mut tick) {
            Ok((hash, _)) => {
                text += &line(&hash, rel);
                files += 1;
                bytes += size;
            }
            Err(Stop::Told(f)) => return Err(f),
            Err(Stop::Read(e)) => {
                failed += 1;
                let f = fail_of(&e, "read");
                job.row(clip(json!({"path": rel, "code": f.code, "text": f.text})));
            }
        }
        meter.done = base + size;
        meter.files += 1;
    }
    // a temporary file, and a rename that replaces nothing
    let part = file.with_file_name(format!(".cq-hash-{}-{}.part", std::process::id(), job.id));
    let write = || -> io::Result<()> {
        let mut f = sys::open_part(&part, true)?;
        io::Write::write_all(&mut f, text.as_bytes())?;
        f.sync_all()?;
        drop(f);
        #[cfg(unix)]
        sys::set_mode(&part, 0o644, false)?;
        sys::rename(&part, &file, false)
    };
    write().map_err(|e| {
        super::file::remove_part(&part);
        fail_of(&e, "write")
    })?;
    Ok(json!({"files": files, "bytes": bytes, "failed": failed}))
}

pub fn check(_: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["file", "folder"])?;
    let file = request_path(job, "file")?;
    let folder = match job.args.get("folder") {
        None | Some(Value::Null) => file.parent().map(Path::to_path_buf).ok_or_else(|| fail("gone"))?,
        _ => request_path(job, "folder")?,
    };
    let mut reader = BufReader::new(sys::open_read(&file).map_err(|e| fail_of(&e, "read"))?);
    let mut wanted = Vec::new();
    let (mut raw, mut lines) = (Vec::new(), 0u64);
    loop {
        raw.clear();
        if (&mut reader).take(64 * 1024).read_until(b'\n', &mut raw).map_err(|e| fail_of(&e, "read"))? == 0 {
            break;
        }
        lines += 1;
        if lines > LINES || (raw.len() == 64 * 1024 && raw.last() != Some(&b'\n')) {
            return Err(Fail::new("io", "This is not a hash file."));
        }
        let text = String::from_utf8_lossy(&raw);
        let text = text.trim_start_matches('\u{feff}');
        if text.trim().is_empty() || text.starts_with([';', '#']) {
            continue;
        }
        wanted.push(parse(text).ok_or_else(|| Fail::new("io", format!("Line {lines} is not a line of a hash file.")))?);
    }
    if wanted.is_empty() {
        return Err(Fail::new("io", "The hash file has no hashes."));
    }
    let mut meter = Meter::new(job, 0);
    meter.phase = "check";
    let (mut same, mut different, mut missing, mut failed, mut new, mut bytes) = (0u64, 0u64, 0u64, 0u64, 0u64, 0u64);
    let mut listed = HashSet::new();
    let mut paths = Vec::new();
    for (_, _, rel) in &wanted {
        let rel = if cfg!(windows) { rel.replace('\\', "/") } else { rel.clone() };
        let rel = rel.strip_prefix("./").unwrap_or(&rel).to_string();
        // a path that leaves the folder, or that passes a link, is never opened
        let path = safe_path(&folder, &rel, false).ok();
        meter.total += path.as_ref().and_then(|p| sys::stat(p).ok()).map_or(0, |i| i.size);
        listed.insert(folded(&rel, cfg!(windows)));
        paths.push((rel, path));
    }
    for ((algo, hash, _), (rel, path)) in wanted.iter().zip(paths) {
        job.alive()?;
        let row = |state: &str, text: &str| job.row(clip(json!({"path": rel, "state": state, "text": text})));
        let info = path.as_ref().map(|p| sys::stat(p));
        match (path.as_ref(), info) {
            (None, _) => {
                failed += 1;
                row("failed", "This path is not in the folder.");
            }
            (Some(_), Some(Err(e))) if e.kind() == io::ErrorKind::NotFound => {
                missing += 1;
                row("missing", "The file is not there.");
            }
            (Some(p), Some(Ok(i))) if i.kind == Kind::File => {
                meter.file = rel.clone();
                let mut tick = |n: u64| {
                    meter.add(n);
                    match job.alive() {
                        Ok(()) => Ok(()),
                        Err(_) => Err(Abort::Stop),
                    }
                };
                match of_disk(p, *algo, &mut tick) {
                    Ok((got, _)) if got == *hash => {
                        same += 1;
                        bytes += i.size;
                    }
                    Ok(_) => {
                        different += 1;
                        bytes += i.size;
                        row("different", "The file is different from its hash.");
                    }
                    Err(Stop::Told(_)) => return Err(Fail::stopped()),
                    Err(Stop::Read(e)) => {
                        failed += 1;
                        row("failed", &fail_of(&e, "read").text);
                    }
                }
                meter.files += 1;
            }
            _ => {
                failed += 1;
                row("failed", "The system can't read this file.");
            }
        }
    }
    let (mut all, mut bad) = (Vec::new(), Vec::new());
    walk(job, &folder, "", 0, &mut all, &mut bad)?;
    for (rel, path, _) in all {
        if path != file && !listed.contains(&folded(&rel, cfg!(windows))) {
            new += 1;
            job.row(clip(json!({"path": rel, "state": "new", "text": "The file is not in the hash file."})));
        }
    }
    Ok(json!({"same": same, "different": different, "missing": missing, "failed": failed, "new": new, "bytes": bytes}))
}
