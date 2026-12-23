//! The copy of one file to all its targets: one reader, one writer thread for each target, a check of each copy, and the rename.
use std::fs::{self, File};
use std::io;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{sync_channel, Receiver, SyncSender, TrySendError};
use std::sync::Arc;
use std::time::{Duration, Instant};

use super::hash::{of_disk, of_source, Algo, Hasher, Stop};
use super::meter::{Abort, Meter};
use super::util::*;
use super::Hooks;
use crate::job::Fail;
use crate::sys::copy::{self as sys, Info, Kind, Volume};

const QUEUE: usize = 64 << 20;
const SMALL: usize = 64 * 1024;
const SECTOR: usize = 4096;

/// What all files of one run share.
pub struct Rules<'a> {
    pub job: &'a str,
    pub algo: Algo,
    /// A hash of the source is wanted.
    pub hash: bool,
    pub read_back: bool,
    pub fill: bool,
    pub permissions: bool,
    pub hooks: &'a Hooks,
}

/// One target of a file.
pub struct Want<'a> {
    pub t: usize,
    pub root: &'a Path,
    pub to: String,
    pub old: Option<(u64, i64)>,
    pub replace: bool,
    pub volume: &'a Volume,
    /// A finished file of this job that is a hard link of the same source.
    pub link_from: Option<PathBuf>,
}

/// A file that is in its place.
#[derive(Debug, Clone, Default)]
pub struct Done {
    pub checked: bool,
    pub hash: String,
    pub size: u64,
    pub mtime: i64,
    /// The name, when it is not the one of the plan.
    pub to: String,
    pub warnings: Vec<String>,
    /// Something of the source did not come along, so a move keeps the source.
    pub keep_source: bool,
    /// The file has parts that could not be read: it has zeros there.
    pub damaged: bool,
}

pub type Outcome = Vec<(usize, Result<Done, Fail>)>;

enum Msg {
    Block(u64, Arc<Vec<u8>>),
    /// All blocks came: the size of the file.
    End(u64),
}

#[cfg(windows)]
fn read_at(f: &File, buf: &mut [u8], at: u64) -> io::Result<usize> {
    std::os::windows::fs::FileExt::seek_read(f, buf, at)
}
#[cfg(windows)]
fn write_at(f: &File, buf: &[u8], at: u64) -> io::Result<usize> {
    std::os::windows::fs::FileExt::seek_write(f, buf, at)
}
#[cfg(unix)]
fn read_at(f: &File, buf: &mut [u8], at: u64) -> io::Result<usize> {
    std::os::unix::fs::FileExt::read_at(f, buf, at)
}
#[cfg(unix)]
fn write_at(f: &File, buf: &[u8], at: u64) -> io::Result<usize> {
    std::os::unix::fs::FileExt::write_at(f, buf, at)
}

fn read_full(f: &File, buf: &mut [u8], at: u64) -> io::Result<()> {
    let mut n = 0;
    while n < buf.len() {
        match read_at(f, &mut buf[n..], at + n as u64) {
            Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
            Ok(k) => n += k,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(())
}
fn write_full(f: &File, buf: &[u8], at: u64) -> io::Result<()> {
    let mut n = 0;
    while n < buf.len() {
        match write_at(f, &buf[n..], at + n as u64) {
            Ok(0) => return Err(io::ErrorKind::WriteZero.into()),
            Ok(k) => n += k,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

/// Writes one part file. A part from before is compared with the source, and the write starts at the first difference, so no
/// part of it has to be believed. Without `End` the file stays as far as it came.
fn write_part(file: File, part: &Path, blocks: Receiver<Msg>, sparse: bool, hooks: &Hooks) -> io::Result<()> {
    let have = file.metadata()?.len();
    let mut same = have > 0;
    let mut old = Vec::new();
    for msg in blocks {
        match msg {
            Msg::Block(at, data) => {
                if same && at + data.len() as u64 <= have {
                    old.resize(data.len(), 0);
                    read_full(&file, &mut old, at)?;
                    if old == *data {
                        continue;
                    }
                }
                if same || at == 0 {
                    same = false;
                    file.set_len(at)?;
                }
                if let Some(e) = hooks.write.as_ref().and_then(|f| f(part, at)) {
                    return Err(e);
                }
                if sparse {
                    // zeros are not written: they stay a hole
                    for (i, piece) in data.chunks(SMALL).enumerate() {
                        if piece.iter().any(|b| *b != 0) {
                            write_full(&file, piece, at + (i * SMALL) as u64)?;
                        }
                    }
                } else {
                    write_full(&file, &data, at)?;
                }
            }
            Msg::End(size) => {
                file.set_len(size)?;
                return file.sync_all();
            }
        }
    }
    Ok(())
}

/// The read of the source after an error: small blocks, then sectors, three times each. `bad` gets the count of the bytes that
/// can't be read, which stay zeros.
fn read_hard(from: (&File, &Path), at: u64, buf: &mut [u8], size: usize, rules: &Rules, meter: &Meter, bad: &mut u64) -> Result<(), Result<io::Error, Abort>> {
    let (src, path) = from;
    for (i, piece) in buf.chunks_mut(size).enumerate() {
        let pos = at + (i * size) as u64;
        let mut last = None;
        for _ in 0..3 {
            meter.check().map_err(Err)?;
            match read_source(src, path, pos, piece, rules.hooks) {
                Ok(()) => {
                    last = None;
                    break;
                }
                Err(e) if code_of(&e) == "damaged" => last = Some(e),
                Err(e) => return Err(Ok(e)),
            }
        }
        let Some(e) = last else { continue };
        if size > SECTOR {
            read_hard(from, pos, piece, SECTOR, rules, meter, bad)?;
        } else if rules.fill {
            piece.fill(0);
            *bad += piece.len() as u64;
        } else {
            return Err(Ok(e));
        }
    }
    Ok(())
}

fn read_source(src: &File, path: &Path, at: u64, buf: &mut [u8], hooks: &Hooks) -> io::Result<()> {
    if let Some(e) = hooks.read.as_ref().and_then(|f| f(path, at, buf.len())) {
        return Err(e);
    }
    read_full(src, buf, at)
}

/// A target while the source is read.
struct Writer<'s> {
    at: usize,
    send: Option<SyncSender<Msg>>,
    thread: Option<std::thread::ScopedJoinHandle<'s, io::Result<()>>>,
    waited: Duration,
}

/// What the read of the source gave.
struct Read {
    hash: String,
    bad: u64,
    errors: Vec<(usize, io::Error)>,
}

enum ReadEnd {
    Abort(Abort),
    Source(io::Error),
}

/// Reads the source once, and gives each block to all writers.
fn pump(source: &Path, size: u64, parts: &[(usize, PathBuf, File)], sparse: bool, rules: &Rules, meter: &mut Meter, names: &[String]) -> Result<Read, ReadEnd> {
    let src = sys::open_read(source).map_err(ReadEnd::Source)?;
    let block = rules.hooks.block.clamp(SECTOR, 8 << 20);
    std::thread::scope(|scope| {
        let mut writers: Vec<Writer> = Vec::new();
        for (at, part, file) in parts {
            let (send, receive) = sync_channel::<Msg>((QUEUE / block).max(1));
            let hooks = rules.hooks;
            let file = file.try_clone();
            let thread = scope.spawn(move || write_part(file?, part, receive, sparse, hooks));
            writers.push(Writer { at: *at, send: Some(send), thread: Some(thread), waited: Duration::ZERO });
        }
        // a slow target makes the read wait here
        let give = |writers: &mut Vec<Writer>, make: &dyn Fn() -> Msg| {
            for w in writers.iter_mut() {
                let Some(send) = &w.send else { continue };
                match send.try_send(make()) {
                    Ok(()) => {}
                    Err(TrySendError::Full(m)) => {
                        let from = Instant::now();
                        if send.send(m).is_err() {
                            w.send = None;
                        }
                        w.waited += from.elapsed();
                    }
                    Err(TrySendError::Disconnected(_)) => w.send = None,
                }
            }
        };
        let mut hasher = rules.hash.then(|| Hasher::new(rules.algo));
        let (mut at, mut bad, started) = (0u64, 0u64, Instant::now());
        let result = loop {
            if at >= size {
                break Ok(());
            }
            if let Err(a) = meter.check() {
                break Err(ReadEnd::Abort(a));
            }
            if writers.iter().all(|w| w.send.is_none()) {
                break Ok(());
            }
            let mut buf = vec![0u8; (size - at).min(block as u64) as usize];
            if let Err(e) = read_source(&src, source, at, &mut buf, rules.hooks) {
                let hard = if code_of(&e) == "damaged" { read_hard((&src, source), at, &mut buf, SMALL, rules, meter, &mut bad) } else { Err(Ok(e)) };
                match hard {
                    Ok(()) => {}
                    Err(Ok(e)) => break Err(ReadEnd::Source(e)),
                    Err(Err(a)) => break Err(ReadEnd::Abort(a)),
                }
            }
            if let Some(h) = &mut hasher {
                h.update(&buf);
            }
            let n = buf.len() as u64;
            let data = Arc::new(buf);
            give(&mut writers, &|| Msg::Block(at, data.clone()));
            at += n;
            meter.limited = writers.iter().max_by_key(|w| w.waited).filter(|w| w.waited > started.elapsed() / 4).map(|w| names[w.at].clone());
            meter.add(n);
            if let Err(a) = meter.throttle(n) {
                break Err(ReadEnd::Abort(a));
            }
        };
        if result.is_ok() {
            give(&mut writers, &|| Msg::End(size));
        }
        let mut errors = Vec::new();
        for w in &mut writers {
            w.send = None;
            if let Some(t) = w.thread.take() {
                match t.join() {
                    Ok(Ok(())) => {}
                    Ok(Err(e)) => errors.push((w.at, e)),
                    Err(_) => errors.push((w.at, io::Error::other("the write failed inside Conqueror"))),
                }
            }
        }
        result.map(|()| Read { hash: hasher.map(Hasher::done).unwrap_or_default(), bad, errors })
    })
}

/// The part file of one target, ready for the write.
fn open_part(part: &Path, sparse: bool) -> Result<File, Fail> {
    let new = match sys::stat(part) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => true,
        Err(e) => return Err(fail_of(&e, "write")),
        Ok(i) if i.kind == Kind::File && i.links == 1 => {
            sys::writable(part);
            #[cfg(unix)]
            sys::set_mode(part, 0o600, false).map_err(|e| fail_of(&e, "write"))?;
            false
        }
        // a second name of another file, or a link: a write would change what it names
        Ok(i) if i.kind != Kind::Folder => {
            sys::remove_link(part).map_err(|e| fail_of(&e, "write"))?;
            true
        }
        Ok(_) => return Err(fail("changed")),
    };
    let file = sys::open_part(part, new).map_err(|e| fail_of(&e, "write"))?;
    if sparse && new {
        let _ = sys::set_sparse(&file);
    }
    Ok(file)
}

pub fn remove_part(part: &Path) {
    sys::writable(part);
    let _ = sys::remove_link(part);
}

/// A part that is ready: the final path, the part path and the open part. Or the outcome when no copy is needed.
type Ready = Result<Option<(PathBuf, PathBuf, File)>, Result<Done, Fail>>;

/// The state of the place where a file goes, before any work.
enum Place {
    Free,
    /// The file is there with these bytes: an earlier run did the rename and had no time for the log.
    There(Done),
}

fn examine(want: &Want, final_path: &Path, source: &Path, src: &Info, rules: &Rules) -> Result<Place, Fail> {
    let there = match sys::stat(final_path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(Place::Free),
        Err(e) => return Err(fail_of(&e, "write")),
        Ok(i) => i,
    };
    if want.replace && there.kind == Kind::File && want.old == Some((there.size, there.mtime)) && !sys::same_id(there.id, src.id) {
        return Ok(Place::Free);
    }
    let alike = there.kind == Kind::File && !sys::same_id(there.id, src.id) && there.size == src.size && there.mtime.abs_diff(src.mtime) < want.volume.step.max(1) as u64;
    if !alike {
        return Err(Fail::new("changed", "A file with this name came after the plan."));
    }
    let read = |e: Stop<()>| match e {
        Stop::Read(e) => fail_of(&e, "read"),
        Stop::Told(()) => fail("io"),
    };
    let hash = of_source(source, rules.algo, |_| Ok(())).map_err(read)?;
    let (copy, uncached) = of_disk(final_path, rules.algo, |_| Ok(())).map_err(read)?;
    if copy != hash {
        return Err(Fail::new("changed", "A file with this name came after the plan."));
    }
    let mut done = Done { checked: rules.read_back && uncached, hash, size: src.size, mtime: src.mtime, ..Default::default() };
    // the earlier run can have left out what the target can't keep, and its line for the log did not come
    if extras_missing(source, final_path, want.volume, rules.permissions) {
        done.warnings.push("The copy does not have all the extra data of this file.".into());
        done.keep_source = true;
    }
    Ok(Place::There(done))
}

/// The copy does not have some of the extra data of the source.
fn extras_missing(source: &Path, copy: &Path, volume: &Volume, all: bool) -> bool {
    let Ok(extras) = sys::extras(source, all) else { return true };
    // the mark of a download is not worth a kept source
    let mut worth = extras.iter().filter(|x| x.name != ":Zone.Identifier:$DATA");
    worth.any(|x| !volume.streams || !sys::same_extra(source, copy, &x.name))
}

/// Gives the part file what the source has beside its bytes.
fn dress(source: &Path, part: &Path, src: &Info, want: &Want, rules: &Rules, done: &mut Done) -> Result<(), Fail> {
    let lost = |done: &mut Done, what: &str, keeps: bool| {
        done.warnings.push(what.to_string());
        done.keep_source |= keeps;
    };
    let extras = sys::extras(source, rules.permissions).map_err(|e| fail_of(&e, "read"))?;
    if !extras.is_empty() && !want.volume.streams {
        // the mark of a download is not worth a kept source
        let keeps = extras.iter().any(|x| x.name != ":Zone.Identifier:$DATA");
        lost(done, "The target can't keep the extra data of this file.", keeps);
    } else {
        for x in &extras {
            #[cfg(windows)]
            {
                copy_stream(&sys::stream_path(source, &x.name), &sys::stream_path(part, &x.name), rules).map_err(|e| Fail::new(e.code, format!("The extra data of the file: {}", e.text)))?;
            }
            #[cfg(unix)]
            if let Err(e) = sys::copy_extra(source, part, &x.name) {
                if !matches!(e.raw_os_error(), Some(libc::ENOTSUP | libc::EPERM)) {
                    return Err(fail_of(&e, "write"));
                }
                lost(done, "The target can't keep all extra data of this file.", true);
            }
        }
    }
    if rules.permissions {
        if let Err(e) = sys::copy_rights(source, part) {
            let text = format!("The owner and the access rights stayed as they are: {e}");
            lost(done, &text, false);
        }
    }
    #[cfg(unix)]
    if let Err(e) = sys::set_mode(part, src.attrs, rules.permissions) {
        lost(done, &format!("The mode stayed as it is: {e}"), false);
    }
    #[cfg(windows)]
    if src.attrs & sys::ENCRYPTED != 0 {
        lost(done, "The copy is not encrypted.", false);
    }
    Ok(())
}

/// Times and attributes, after all writes.
pub fn finish_attributes(to: &Path, src: &Info, done: &mut Done) {
    if let Err(e) = sys::set_times(to, src) {
        done.warnings.push(format!("The times stayed as they are: {e}"));
    }
    #[cfg(windows)]
    if let Err(e) = sys::set_attrs(to, src.attrs) {
        done.warnings.push(format!("The attributes stayed as they are: {e}"));
    }
}

/// One alternate data stream, with the same check as the main part.
#[cfg(windows)]
fn copy_stream(from: &Path, to: &Path, rules: &Rules) -> Result<(), Fail> {
    let read = |e: io::Error| fail_of(&e, "read");
    let write = |e: io::Error| fail_of(&e, "write");
    let mut a = sys::open_read(from).map_err(read)?;
    let mut b = File::create(to).map_err(write)?;
    let mut h = Hasher::new(Algo::Sha256);
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = io::Read::read(&mut a, &mut buf).map_err(read)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
        io::Write::write_all(&mut b, &buf[..n]).map_err(write)?;
    }
    b.sync_all().map_err(write)?;
    drop(b);
    if rules.read_back {
        let (copy, _) = of_disk::<()>(to, Algo::Sha256, |_| Ok(())).map_err(|e| match e {
            Stop::Read(e) => read(e),
            Stop::Told(()) => fail("io"),
        })?;
        if copy != h.done() {
            return Err(fail("different"));
        }
    }
    Ok(())
}

/// Renames the part file to its place. `damaged`: it takes a name of its own and replaces nothing.
fn put(part: &Path, final_path: &Path, want: &Want, damaged: bool) -> Result<String, Fail> {
    let changed = || Fail::new("changed", "A file with this name came after the plan.");
    if damaged {
        let name = final_path.file_name().and_then(|n| n.to_str()).ok_or_else(|| fail("name"))?;
        let marked = marked(name, " (damaged)");
        for k in 1..1000 {
            let n = if k == 1 { marked.clone() } else { numbered(&marked, k) };
            match sys::rename(part, &final_path.with_file_name(&n), false) {
                Ok(()) => {
                    let folder = want.to.rsplit_once('/').map_or("", |x| x.0);
                    return Ok(join_rel(folder, &n));
                }
                Err(e) if code_of(&e) == "changed" => {}
                Err(e) => return Err(fail_of(&e, "write")),
            }
        }
        return Err(changed());
    }
    let mut replace = false;
    if want.replace {
        match sys::stat(final_path) {
            Ok(i) if i.kind == Kind::File && want.old == Some((i.size, i.mtime)) && sys::named(final_path) => replace = true,
            Ok(_) => return Err(changed()),
            Err(e) if e.kind() == io::ErrorKind::NotFound => {}
            Err(e) => return Err(fail_of(&e, "write")),
        }
    }
    let attrs = if replace { sys::writable(final_path) } else { None };
    sys::rename(part, final_path, replace).map_err(|e| {
        #[cfg(windows)]
        if let Some(a) = attrs {
            let _ = sys::set_attrs(final_path, a);
        }
        let _ = attrs;
        fail_of(&e, "write")
    })?;
    Ok(String::new())
}

/// A second name of a file that the job copied before. None: the target can't do that here, and a copy is the way.
fn hard_link(want: &Want, final_path: &Path, part: &Path, src: &Info, rules: &Rules) -> Option<Result<Done, Fail>> {
    let first = want.link_from.as_ref()?;
    let i = sys::stat(first).ok().filter(|i| i.kind == Kind::File && i.size == src.size && i.mtime.abs_diff(src.mtime) < want.volume.step.max(1) as u64)?;
    remove_part(part);
    fs::hard_link(first, part).ok()?;
    let done = Done { checked: rules.read_back, size: i.size, mtime: src.mtime, ..Default::default() };
    let result = put(part, final_path, want, false).map(|_| done);
    if result.is_err() {
        // the attributes belong to the first name too: only the second name goes away
        let _ = sys::remove_link(part);
    }
    Some(result)
}

/// Copies the file `source` to each target in `wants`. An error of one target does not stop the others.
///
/// The second value: a stop or a pause ended the work. The outcomes are then only those that are final; the parts stay.
pub fn copy_file(source: &Path, n: u32, wants: &[Want], rules: &Rules, meter: &mut Meter, names: &[String]) -> (Outcome, Option<Abort>) {
    let mut out: Outcome = Vec::new();
    let all = |wants: &[Want], out: &mut Outcome, f: Fail| {
        for w in wants {
            if !out.iter().any(|o| o.0 == w.t) {
                out.push((w.t, Err(f.clone())));
            }
        }
    };
    let base = meter.done;
    // the targets that still want a copy
    let mut open: Vec<usize> = (0..wants.len()).collect();
    for attempt in 0..2 {
        meter.done = base;
        let last = attempt == 1;
        let before = match sys::stat(source) {
            Ok(i) if i.kind == Kind::File => i,
            Ok(_) => {
                all(wants, &mut out, fail("changed"));
                break;
            }
            Err(e) => {
                all(wants, &mut out, fail_of(&e, "read"));
                break;
            }
        };
        let sparse = before.sparse;
        let mut parts: Vec<(usize, PathBuf, File)> = Vec::new();
        let mut finals: Vec<(usize, PathBuf, PathBuf)> = Vec::new();
        open.retain(|&k| {
            let w = &wants[k];
            let ready = (|| -> Ready {
                let final_path = safe_path(w.root, &w.to, true).and_then(|p| own_name(p, before.size, before.mtime, w.volume.step)).map_err(Err)?;
                let other = renamed(&w.to, &final_path);
                let part = beside(&final_path, rules.job, n, "part");
                match examine(w, &final_path, source, &before, rules).map_err(Err)? {
                    Place::There(mut done) => {
                        done.to = other.clone();
                        remove_part(&part);
                        return Err(Ok(done));
                    }
                    Place::Free => {}
                }
                if let Some(r) = hard_link(w, &final_path, &part, &before, rules) {
                    return Err(r.map(|mut d| {
                        d.to = other.clone();
                        d
                    }));
                }
                let file = open_part(&part, sparse && w.volume.sparse).map_err(Err)?;
                Ok(Some((final_path, part, file)))
            })();
            match ready {
                Ok(Some((final_path, part, file))) => {
                    finals.push((k, final_path, part.clone()));
                    parts.push((k, part, file));
                    true
                }
                Ok(None) => false,
                Err(r) => {
                    out.push((w.t, r));
                    false
                }
            }
        });
        if open.is_empty() {
            break;
        }
        let targets: Vec<String> = wants.iter().map(|w| names[w.t].clone()).collect();
        meter.phase = "copy";
        let read = pump(source, before.size, &parts, sparse, rules, meter, &targets);
        drop(parts);
        let remove = |finals: &[(usize, PathBuf, PathBuf)]| finals.iter().for_each(|f| remove_part(&f.2));
        let read = match read {
            Ok(r) => r,
            Err(ReadEnd::Abort(a)) => return (out, Some(a)),
            Err(ReadEnd::Source(e)) => {
                let f = fail_of(&e, "read");
                // a drive that went away can come back: the part stays. Other errors leave no file
                if f.code == "changed" && !last {
                    remove(&finals);
                    continue;
                }
                if f.code != "gone" {
                    remove(&finals);
                }
                all(wants, &mut out, f);
                break;
            }
        };
        let after = sys::stat(source).ok();
        if after.is_none_or(|a| a.size != before.size || a.mtime != before.mtime) {
            remove(&finals);
            if !last {
                continue;
            }
            all(wants, &mut out, Fail::new("changed", "The source changed while Conqueror read it."));
            break;
        }
        for (k, e) in read.errors {
            let f = fail_of(&e, "write");
            out.push((wants[k].t, Err(f.clone())));
            open.retain(|x| *x != k);
            if f.code != "gone" {
                finals.iter().filter(|x| x.0 == k).for_each(|x| remove_part(&x.2));
            }
        }
        // the check of each copy, and the rename
        let mut again = Vec::new();
        for (k, final_path, part) in finals.iter().filter(|f| open.contains(&f.0)) {
            let w = &wants[*k];
            if let Some(h) = &rules.hooks.written {
                h(part);
            }
            let mut done = Done { hash: read.hash.clone(), size: before.size, mtime: before.mtime, damaged: read.bad > 0, ..Default::default() };
            if rules.read_back {
                meter.phase = "check";
                let share = wants.len().max(1) as u64;
                let mut tick = |n: u64| {
                    meter.add(n / share);
                    meter.check()
                };
                match of_disk(part, rules.algo, &mut tick) {
                    Ok((hash, uncached)) if hash == read.hash => {
                        done.checked = uncached;
                        if !uncached {
                            done.warnings.push("The system can't read this target past its cache, so the copy is not checked.".into());
                        }
                    }
                    Ok(_) => {
                        remove_part(part);
                        if last {
                            out.push((w.t, Err(fail("different"))));
                        } else {
                            again.push(*k);
                        }
                        continue;
                    }
                    Err(Stop::Told(a)) => return (out, Some(a)),
                    Err(Stop::Read(e)) => {
                        remove_part(part);
                        out.push((w.t, Err(fail_of(&e, "read"))));
                        continue;
                    }
                }
            }
            let result = dress(source, part, &before, w, rules, &mut done).and_then(|()| {
                finish_attributes(part, &before, &mut done);
                put(part, final_path, w, done.damaged)
            });
            match result {
                Ok(to) => {
                    done.to = if to.is_empty() { renamed(&w.to, final_path) } else { to };
                    if let Some(up) = final_path.parent() {
                        sys::sync_folder(up);
                    }
                    out.push((w.t, Ok(done)));
                }
                Err(f) => {
                    remove_part(part);
                    out.push((w.t, Err(f)));
                }
            }
        }
        open = again;
        if open.is_empty() {
            break;
        }
    }
    (out, None)
}

