//! Start media: `media_raw`, `media_windows`, `media_files`, `media_linux`, `media_pi` and `media_multi`. One file goes to 1 to 8 disks at the same
//! time. `media_multi` puts the files of several discs on each disk (multi.rs).
//!
//! The order on each disk is the one of a clone: checks, locks, zeros over both ends, content, save, check, and the start of the disk
//! last. A stop or a failure before the last part leaves a disk without a table. One reader gives the content to a writer for each disk.
//! The reader keeps the SHA-256 of each MiB, and each writer reads its disk back and compares.
use std::fmt;
use std::io::Read;
use std::path::PathBuf;
use std::sync::mpsc::{sync_channel, Receiver, SyncSender};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::Instant;

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};

use super::change::{guid_of, merge, new_guid, no, overlap, write_stage, Out1, Put, Random, Stage, Stop, MIB};
use super::dev::{Facts, Fence, Reading, Sys};
use super::fatfill::{self, File, Tree};
use super::plan::{self, Check};
use super::request::{self, list, number, object, text, DiskReq, Op, Request, Source, MOST_TARGETS};
use super::run::{Control, Progress, CHUNK};
use super::tables::{self, Entry, Gpt};
use super::{event, mkext4, mkfat, multi, pi};
use crate::dev::{Aligned, Dev};
use crate::fs::{fat::Fat, read_extents, u32le, FileSystem, Walk};
use crate::job::{Fail, Out};
use crate::media::stream::{fill, read_fail, Start, Stream};
use crate::media::wim::{self, Seg, View, Wim};
use crate::media::{self, Info, Persist, FAT_MOST};
use crate::table::{self, Style};

/// The size of a part of a split Windows image. Windows itself uses numbers near this one.
const PART: u64 = 4000 * MIB;
const SECTOR: u64 = 512;
pub(super) const DATA: &str = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7";
pub(super) const LINUX: &str = "0fc63daf-8483-4772-8e79-3d69d8477de4";
/// The most parts of a stick in the queue of one writer.
const QUEUE: usize = 4;

enum What {
    Raw,
    Windows { label: [u8; 11], gpt: bool, unattend: Option<String> },
    Files { label: [u8; 11], gpt: bool },
    Linux { persist: u64, kind: Persist, label: Option<String> },
    Pi(pi::Settings),
    Multi(Vec<multi::One>),
}

pub struct Wanted {
    name: &'static str,
    file: PathBuf,
    sha256: Option<String>,
    what: What,
    /// The members of the request for the hash of the plan. A secret is "set".
    args: Value,
    split: (u64, u64),
}
impl Wanted {
    fn files(&self) -> bool {
        matches!(self.what, What::Windows { .. } | What::Files { .. } | What::Multi(_))
    }
    /// All files that the operation reads.
    fn sources(&self) -> Vec<&PathBuf> {
        match &self.what {
            What::Multi(list) => list.iter().map(|o| &o.file).collect(),
            _ => vec![&self.file],
        }
    }
}
impl fmt::Debug for Wanted {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Wanted({} {})", self.name, self.args)
    }
}

/// The full path of a file in a request.
pub(super) fn full_file(v: &Value) -> Result<PathBuf, Fail> {
    let file = PathBuf::from(text(v, "file")?);
    if file.is_absolute() { Ok(file) } else { Err(Fail::protocol("`file` is not a full path.")) }
}
/// A SHA-256 of a request.
pub(super) fn sum_of(v: Option<&Value>) -> Result<Option<String>, Fail> {
    match v.map(|s| text(s, "sha256")).transpose()? {
        Some(s) if s.len() == 64 && s.bytes().all(|c| c.is_ascii_hexdigit()) => Ok(Some(s.to_ascii_lowercase())),
        None => Ok(None),
        Some(_) => Err(Fail::protocol("`sha256` is not 64 hex digits.")),
    }
}

/// The request of one of these operations. None: `op` is another one.
pub fn parse(v: &Value) -> Result<Option<Request>, Fail> {
    let (name, known): (&'static str, &[&str]) = match v["op"].as_str() {
        Some("media_raw") => ("media_raw", &[]),
        Some("media_windows") => ("media_windows", &["label", "scheme", "unattend", "split"]),
        Some("media_files") => ("media_files", &["label", "scheme"]),
        Some("media_linux") => ("media_linux", &["persist", "kind", "label"]),
        Some("media_multi") => ("media_multi", &["items", "split"]),
        Some("media_pi") => ("media_pi", &["host", "user", "password", "ssid", "psk", "country", "ssh"]),
        _ => return Ok(None),
    };
    let many = name == "media_multi";
    let one: &[&str] = if many { &[] } else { &["file", "sha256"] };
    let all = [&["v", "do", "op", "targets", "plan"], one, known].concat();
    let o = object(v, "the request", &all)?;
    if v["v"] != 1 {
        return Err(Fail::protocol("The version of the request is not 1."));
    }
    let apply = match v["do"].as_str() {
        Some("plan") => false,
        Some("apply") => true,
        _ => return Err(Fail::protocol("`do` is not identify, plan or apply.")),
    };
    let targets = list(&v["targets"], "targets", MOST_TARGETS)?.iter().map(|t| request::disk(t, false)).collect::<Result<Vec<_>, _>>()?;
    if targets.is_empty() {
        return Err(Fail::protocol("The request has no target."));
    }
    let given = |key: &str| o.get(key).filter(|v| !v.is_null());
    let items = if many { multi::parse(&v["items"])? } else { Vec::new() };
    let (file, sha256) = match items.first() {
        Some(i) => (i.file.clone(), None),
        None => (full_file(&v["file"])?, sum_of(given("sha256"))?),
    };
    let label = |default: &str| {
        let t = given("label").map_or(Ok(String::new()), |l| text(l, "label"))?;
        let t = if t.trim().is_empty() { default } else { &t };
        mkfat::label(t).ok_or_else(|| Fail::protocol("`label` has more than 11 characters or one that FAT32 can't have."))
    };
    let gpt = |default: bool| match given("scheme").map(|s| s.as_str()) {
        None => Ok(default),
        Some(Some("gpt")) => Ok(true),
        Some(Some("mbr")) => Ok(false),
        _ => Err(Fail::protocol("`scheme` is not gpt or mbr.")),
    };
    let what = match name {
        "media_raw" => What::Raw,
        "media_windows" => {
            let unattend = given("unattend").map(|u| text(u, "unattend")).transpose()?.filter(|u| !u.trim().is_empty());
            if unattend.as_ref().is_some_and(|u| !u.trim_start_matches('\u{feff}').trim_start().starts_with('<')) {
                return Err(Fail::protocol("`unattend` is not XML."));
            }
            What::Windows { label: label("WINDOWS")?, gpt: gpt(true)?, unattend }
        }
        "media_files" => What::Files { label: label("LINUX")?, gpt: gpt(false)? },
        "media_linux" => What::Linux {
            persist: number(&v["persist"], "persist")?,
            kind: match v["kind"].as_str() {
                Some("casper") => Persist::Casper,
                Some("debian") => Persist::Debian,
                _ => return Err(Fail::protocol("`kind` is not casper or debian.")),
            },
            label: match given("label").map(|l| text(l, "label")).transpose()? {
                Some(l) if matches!(l.as_str(), "casper-rw" | "writable" | "persistence") => Some(l),
                None => None,
                _ => return Err(Fail::protocol("`label` is not casper-rw, writable or persistence.")),
            },
        },
        "media_multi" => What::Multi(items),
        _ => What::Pi(pi::Settings::parse(o)?),
    };
    // the tests split small files
    let split = match given("split") {
        Some(n) if cfg!(any(feature = "devtools", test)) => (number(n, "split")?, number(n, "split")?),
        Some(_) => return Err(Fail::protocol("Unknown member of the request: split.")),
        None => (FAT_MOST, PART),
    };
    let mut args: Map<String, Value> = [known, &["file", "sha256"]].concat().iter().filter_map(|k| Some((k.to_string(), o.get(*k)?.clone()))).collect();
    for secret in ["password", "psk", "unattend"] {
        if let Some(s) = args.get_mut(secret).filter(|s| s.as_str().is_some_and(|t| !t.is_empty())) {
            *s = json!("set");
        }
    }
    let args = Value::Object(args);
    Ok(Some(Request {
        apply,
        op: Op::Media,
        source: Source::Media(Arc::new(Wanted { name, file, sha256, what, args, split })),
        targets,
        parts: Vec::new(),
        grow: None,
        used: false,
        clean: false,
        new_ids: false,
        check: true,
        delta: false,
        skip_bad: false,
        gpt: false,
        efi: 0,
        plan: o.get("plan").map_or(Ok(String::new()), |p| text(p, "plan"))?,
        change: None,
    }))
}

/// Where the bytes of an item come from.
pub(super) enum Body {
    /// The image as it is, from its start.
    Stream,
    /// A file of a disc.
    Disc(Arc<dyn Dev>, crate::fs::Entry),
    Bytes(Arc<Vec<u8>>),
    /// A part of the split Windows image.
    Set(Vec<Seg>),
}

/// One file, or the whole image. Its bytes are in one piece on each disk.
pub(super) struct Item {
    pub path: String,
    pub size: u64,
    pub body: Body,
}

/// The files of the split Windows image, and the image itself.
pub(super) struct Set {
    whole: Wim,
    view: View,
    /// The numbers of its items.
    pub items: std::ops::Range<usize>,
}

/// The source, as the plan and the run see it.
pub(super) struct From {
    pub stream: Stream,
    pub info: Info,
    /// The bytes of the image.
    pub size: u64,
    pub items: Vec<Item>,
    pub tree: Option<Tree>,
    /// The volumes of `media_multi`, and its other files with the hashes that they must have.
    pub vols: Vec<multi::Vol>,
    pub more: Vec<(Stream, Option<String>)>,
    pub set: Option<Set>,
    /// The first bytes of a raw image, with the changes of `edits`. They go to the disk last.
    head: Vec<u8>,
    /// Bytes that are different on the stick.
    edits: Vec<(u64, Vec<u8>)>,
    pub dev: Option<Arc<dyn Dev>>,
    persist: Option<Persistent>,
    /// The first byte of the start partition of a Raspberry Pi image, and the way of its first start.
    pi: Option<(u64, pi::Way)>,
    /// (check, status, text, fix)
    pub notes: Vec<(&'static str, &'static str, String, &'static str)>,
}
impl From {
    pub fn new(stream: Stream, info: Info, size: u64) -> From {
        let dev = stream.dev();
        From { stream, info, size, items: Vec::new(), tree: None, vols: Vec::new(), more: Vec::new(), set: None, head: Vec::new(), edits: Vec::new(), dev, persist: None, pi: None, notes: Vec::new() }
    }
}

struct Persistent {
    label: String,
    word: &'static str,
    /// The start entries have the word already.
    patched: bool,
}

/// A new FAT32 volume on a disk.
pub(super) struct NewFat {
    pub start: u64,
    pub length: u64,
    pub boot: Vec<u8>,
    pub items: std::ops::Range<usize>,
}

/// All writes for one disk.
#[derive(Default)]
pub(super) struct Spot {
    pub wipe: Stage,
    /// The place of each item.
    pub at: Vec<u64>,
    /// The bytes on the disk behind an item that become zeros, up to the end of its cluster or sector.
    pub pads: Vec<u64>,
    /// The stages after the content.
    pub after: Vec<Stage>,
    /// The start of the disk.
    pub last: Vec<Stage>,
    pub parts: Vec<Out1>,
    /// (kind, partition, start, length)
    pub steps: Vec<(&'static str, u32, u64, u64)>,
    pub min: u64,
    /// The new FAT32 volumes. Their boot sectors are not on the disk during the check.
    pub fats: Vec<NewFat>,
}
impl Spot {
    fn ranges(&self, from: &From) -> Vec<(u64, u64)> {
        let puts = [&self.wipe].into_iter().chain(&self.after).chain(&self.last).flat_map(|s| &s.puts).map(|p| (p.at, p.len()));
        merge(puts.chain(self.at.iter().zip(&self.pads).zip(&from.items).map(|((at, pad), i)| (*at, i.size + pad))).collect())
    }
    fn stages(&self) -> u64 {
        [&self.wipe].into_iter().chain(&self.after).chain(&self.last).flat_map(|s| &s.puts).map(Put::len).sum()
    }
}

struct Plan {
    checks: Vec<(usize, Check)>,
    from: Option<From>,
    spots: Vec<Spot>,
}
impl Plan {
    fn check(&mut self, target: usize, id: &'static str, status: &'static str, detail: impl Into<String>, fix: &str) {
        self.checks.push((target, Check { id, status, detail: detail.into(), fix: fix.into() }));
    }
    fn hash(&self, req: &Request, w: &Wanted) -> String {
        let targets: Vec<Value> = req.targets.iter().map(plan::identity).collect();
        let source = self.from.as_ref().map(|f| {
            let more: Vec<Value> = f.more.iter().map(|m| json!([m.0.file_size, m.0.changed])).collect();
            json!([f.stream.file_size, f.stream.changed, f.size, more])
        });
        let spots: Vec<Value> = self.from.iter().flat_map(|f| self.spots.iter().map(|s| json!([s.ranges(f), s.parts.iter().map(|p| json!([p.number, p.start, p.length, p.fs])).collect::<Vec<_>>()]))).collect();
        tables::hex(&Sha256::digest(json!({"op": w.name, "args": w.args, "targets": targets, "source": source, "spots": spots}).to_string().as_bytes()))
    }
}

/// Reads bytes of a part of a split image.
fn read_segs(segs: &[Seg], view: &dyn Dev, mut offset: u64, buf: &mut [u8]) -> Result<(), Fail> {
    let mut done = 0;
    for s in segs {
        if offset >= s.len() {
            offset -= s.len();
            continue;
        }
        let n = (s.len() - offset).min((buf.len() - done) as u64) as usize;
        let to = &mut buf[done..done + n];
        match s {
            Seg::Bytes(b) => to.copy_from_slice(&b[offset as usize..offset as usize + n]),
            Seg::From(r) => view.read_at(r.start + offset, to).map_err(|e| Fail::new("read", format!("The file can't be read: {e}")))?,
        }
        done += n;
        offset = 0;
        if done == buf.len() {
            return Ok(());
        }
    }
    Err(Fail::new("engine", "A part of the Windows image is too short."))
}

fn overlay(edits: &[(u64, Vec<u8>)], at: u64, buf: &mut [u8]) {
    let end = at + buf.len() as u64;
    for (e, data) in edits {
        let (from, to) = (at.max(*e), end.min(e + data.len() as u64));
        if from < to {
            buf[(from - at) as usize..(to - at) as usize].copy_from_slice(&data[(from - e) as usize..(to - e) as usize]);
        }
    }
}

/// The names of the lists of hashes on a disc.
pub(super) const LISTS: [&str; 3] = ["/md5sum.txt", "/sha256sum.txt", "/sha256sums.txt"];

/// Puts the hash of the changed file into a list of hashes. True: the list had it.
pub(super) fn rehash(text: &mut [u8], path: &str, before: &[u8], after: &[u8]) -> bool {
    use md5::Digest as _;
    let mut changed = false;
    for (a, b) in [(tables::hex(&md5::Md5::digest(before)), tables::hex(&md5::Md5::digest(after))), (tables::hex(&Sha256::digest(before)), tables::hex(&Sha256::digest(after)))] {
        let mut from = 0;
        while let Some(n) = text[from..].windows(a.len()).position(|w| w == a.as_bytes()).map(|n| n + from) {
            let line = text[n..].split(|c| *c == b'\n').next().unwrap_or_default().trim_ascii_end();
            if line.ends_with(path.as_bytes()) {
                text[n..n + b.len()].copy_from_slice(b.as_bytes());
                changed = true;
            }
            from = n + a.len();
        }
    }
    changed
}

/// The start entries get the word for the space for changes. The word takes the place of "quiet splash", so no file changes its length. The
/// lists of hashes on the disc change too, because Ubuntu compares them at each start.
fn patch_entries(dev: &dyn Dev, disc: &crate::image::iso::Disc, word: &str) -> Vec<(u64, Vec<u8>)> {
    let old = b" quiet splash";
    let mut new = format!(" {word}").into_bytes();
    new.resize(old.len(), b' ');
    let small = |e: &&crate::fs::Entry| !e.folder && !e.link && e.size > 0 && e.size <= MIB && e.extents.len() == 1;
    let read = |e: &crate::fs::Entry| {
        let mut b = vec![0; e.size as usize];
        read_extents(dev, e, 0, &mut b).ok().map(|_| b)
    };
    let lower = |e: &crate::fs::Entry| e.path.to_ascii_lowercase();
    // a signature of a start file: a changed file does not start
    if disc.entries.iter().any(|e| lower(e).starts_with("/boot/grub/") && lower(e).ends_with(".sig")) {
        return Vec::new();
    }
    let mut lists: Vec<(u64, Vec<u8>, bool)> = Vec::new();
    for e in disc.entries.iter().filter(small).filter(|e| LISTS.contains(&lower(e).as_str())) {
        if let (Some(b), Some(at)) = (read(e), e.extents[0].offset) {
            lists.push((at, b, false));
        }
    }
    let mut edits = Vec::new();
    for e in disc.entries.iter().filter(small) {
        let p = lower(e);
        if !(p.ends_with(".cfg") && ["/boot/grub/", "/isolinux/", "/syslinux/", "/efi/boot/"].iter().any(|f| p.starts_with(f))) {
            continue;
        }
        let (Some(before), Some(at)) = (read(e), e.extents[0].offset) else { continue };
        let mut after = before.clone();
        let mut i = 0;
        while i + old.len() <= after.len() {
            // only on a line that starts Linux
            let line = after[..i].iter().rposition(|c| *c == b'\n').map_or(0, |n| n + 1);
            let start = after[line..].trim_ascii_start();
            if after[i..].starts_with(old) && [&b"linux"[..], b"append", b"kernel"].iter().any(|k| start.get(..k.len()).is_some_and(|s| s.eq_ignore_ascii_case(k))) {
                after[i..i + old.len()].copy_from_slice(&new);
                i += old.len();
            } else {
                i += 1;
            }
        }
        if after == before {
            continue;
        }
        for (_, text, changed) in &mut lists {
            *changed |= rehash(text, &e.path, &before, &after);
        }
        edits.push((at, after));
    }
    if !edits.is_empty() {
        edits.extend(lists.into_iter().filter(|l| l.2).map(|l| (l.0, l.1)));
    }
    edits
}

/// The name of the space for changes: Ubuntu 19.10 and Mint 20 changed it.
pub(super) fn casper_label(info: &Info) -> &'static str {
    let mut n = info.version.split('.').map(|p| p.parse::<u32>().unwrap_or(0));
    let (major, minor) = (n.next().unwrap_or(0), n.next().unwrap_or(0));
    let old = match () {
        () if major == 0 => false,
        () if info.name.contains("Mint") => major < 20,
        () if info.name.contains("buntu") => (major, minor) < (19, 10),
        () => false,
    };
    if old { "casper-rw" } else { "writable" }
}

/// Opens the file and finds out what goes to the sticks.
fn prepare(w: &Wanted, req: &Request, control: &Control, out: &Out) -> Result<From, Stop> {
    if let What::Multi(list) = &w.what {
        let seed = json!([w.args, req.targets.first().map(plan::identity)]).to_string();
        return multi::prepare(list, w.split, &seed, control);
    }
    let mut stream = Stream::open(&w.file)?;
    let info = media::info(&stream, &mut || control.go())?;
    let by_files = w.files() || matches!(w.what, What::Linux { .. });
    if let (true, Some(e)) = (by_files, &info.fault) {
        return Err(e.clone().into());
    }
    if by_files && info.is_disc && info.disc.is_none() {
        return no("packed", "Conqueror can't read the files in a packed image.", "Unpack the file first.");
    }
    // a `.gz` file does not tell how much comes, so this progress has no total
    let mut progress = Progress::new(out, "read", 0, None);
    let size = stream.size(&mut |n| {
        if n % (64 * MIB) == 0 && n > 0 {
            progress.at(n);
        }
        control.go()
    })?;
    if size == 0 {
        return no("empty", "The image is empty.", "Get the file again.");
    }
    // a packed file can tell each number, and the sums with it must not start again at 0
    if size > i64::MAX as u64 {
        return Err(Fail::new("damaged", "The image is damaged: its size is wrong.").into());
    }
    let mut f = From::new(stream, info, size);
    if !w.files() {
        raw_of(w, &mut f)?;
        return Ok(f);
    }
    let answer = match &w.what {
        What::Windows { unattend: Some(u), .. } => Some(u.as_str()),
        _ => None,
    };
    files_of(matches!(w.what, What::Windows { .. }), answer, w.split, &mut f, control)?;
    if let (What::Files { label, .. }, Some(dev), Some(disc)) = (&w.what, &f.dev, &f.info.disc) {
        label_of_start(&**dev, disc, label)?;
    }
    Ok(f)
}

fn raw_of(w: &Wanted, f: &mut From) -> Result<(), Stop> {
    let i = &f.info;
    if i.is_disc && !i.hybrid {
        let fix = if i.kind == "windows" { "Use the operation for Windows sticks." } else { "Use the operation that copies the files." };
        return no("not_hybrid", "This disc image can start only from a real disc. As it is, a stick with it doesn't start.", fix);
    }
    f.items.push(Item { path: String::new(), size: f.size, body: Body::Stream });
    match &w.what {
        What::Linux { kind, label, .. } => {
            if i.persist != Some(*kind) {
                return no("persist", format!("This image isn't a live system of the kind {}.", kind.name()), "Write the image without space for changes.");
            }
            let (Some(dev), Some(disc)) = (&f.dev, &i.disc) else { return no("packed", "Conqueror can't read the files in a packed image.", "Unpack the file first.") };
            let (own, word) = match kind {
                Persist::Casper => (casper_label(i), "persistent"),
                Persist::Debian => ("persistence", "persistence"),
            };
            f.edits = patch_entries(&**dev, disc, word);
            let patched = !f.edits.is_empty();
            let label = label.clone().unwrap_or_else(|| own.into());
            f.notes.push(match patched {
                true => ("persist_word", "ok", format!("Conqueror adds the word {word} to the start entries, so the system keeps its changes."), ""),
                false => ("persist_word", "warn", format!("The system keeps its changes only when the start entry has the word {word}. Conqueror can't add it to this image."), "Press E in the start menu and add the word to the line with linux."),
            });
            f.persist = Some(Persistent { label, word, patched });
        }
        What::Pi(s) => {
            let v = pi_volume(f)?;
            let Some(v) = v.filter(|v| v.start >= MIB && v.start + v.clusters * v.cluster < f.size && v.sector == SECTOR) else {
                return no("not_pi", "This image isn't Raspberry Pi OS or a system like it.", "Write the image without settings for the first start.");
            };
            if s.is_empty() {
                f.notes.push(("first_start", "warn", "The request has no settings for the first start.".into(), ""));
            }
            let way = pi::way(&v);
            f.notes.extend(pi::limits(way, s).into_iter().map(|t| ("first_start", "warn", t, "")));
            f.pi = Some((v.start, way));
        }
        _ => {}
    }
    f.head = f.stream.head(MIB)?;
    overlay(&f.edits, 0, &mut f.head);
    f.head.resize(f.head.len().next_multiple_of(SECTOR as usize), 0);
    Ok(())
}

fn pi_volume(f: &From) -> Result<Option<media::fat::Volume>, Fail> {
    if let Some(d) = &f.dev {
        return Ok(media::pi_volume(d));
    }
    // the same start of the image as in `media::info`
    for len in [64 * MIB, 640 * MIB] {
        let d: Arc<dyn Dev> = Arc::new(Start { data: f.stream.head(len)?, size: f.size });
        match media::pi_volume(&d) {
            Some(v) if v.text("cmdline.txt").is_none() && len < f.size => {}
            v => return Ok(v),
        }
    }
    Ok(None)
}

/// The files of a disc for a FAT32 volume. `split`: the largest file, and the size of the parts of a Windows image above it.
pub(super) fn files_of(windows: bool, answer: Option<&str>, split: (u64, u64), f: &mut From, control: &Control) -> Result<(), Stop> {
    let (Some(dev), Some(disc)) = (f.dev.clone(), f.info.disc.clone()) else { return no("not_disc", "This file isn't a disc image.", "Write the image as it is.") };
    if windows && f.info.kind != "windows" {
        return no("not_windows", "This disc doesn't have the setup of Windows.", "Choose another file.");
    }
    let start = |e: &crate::fs::Entry| e.path.to_ascii_lowercase().starts_with("/efi/boot/boot") && e.path.to_ascii_lowercase().ends_with(".efi") && !e.folder;
    if !disc.entries.iter().any(start) {
        let fix = if windows { "Use a disc image of a newer Windows." } else { "Write the image as it is, if it permits that." };
        return no("no_uefi", "The disc has no start file for UEFI, so a stick with its files doesn't start.", fix);
    }
    let mut links = 0;
    let mut list: Vec<&crate::fs::Entry> = Vec::new();
    for e in disc.entries.iter().filter(|e| !e.folder) {
        if e.link || e.other {
            links += 1;
        } else if !(answer.is_some() && e.path.eq_ignore_ascii_case("/autounattend.xml")) {
            list.push(e);
        }
    }
    // the order of the disc, so the read is fast
    list.sort_by_key(|e| e.extents.first().and_then(|x| x.offset));
    let image = if windows { media::windows_image(&disc).filter(|i| i.size > split.0) } else { None };
    for e in list {
        control.go()?;
        if image.is_some_and(|i| i.path == e.path) {
            let view = View { dev: dev.clone(), file: e.clone() };
            if !e.path.to_ascii_lowercase().ends_with(".wim") {
                return no("wim_solid", format!("{} is too large for FAT32, and Conqueror can't split a file of this kind.", e.path), "Use a disc image with the file install.wim.");
            }
            let whole = wim::open(&view)?;
            if let Some(why) = whole.no_split() {
                return no("wim_solid", format!("{why} FAT32 needs parts below 4 GB."), "Use a disc image with a usual install.wim.");
            }
            let first = f.items.len();
            let folder = e.path.rsplit_once('/').map_or("", |p| p.0);
            for (n, segs) in whole.split(e.size, split.1)?.into_iter().enumerate() {
                let path = if n == 0 { format!("{folder}/install.swm") } else { format!("{folder}/install{}.swm", n + 1) };
                f.items.push(Item { path, size: segs.iter().map(Seg::len).sum(), body: Body::Set(segs) });
            }
            f.notes.push(("split", "ok", format!("The Windows image is larger than 4 GB, so it goes to the stick in {} parts. The setup of Windows knows them.", f.items.len() - first), ""));
            f.set = Some(Set { whole, view, items: first..f.items.len() });
            continue;
        }
        f.items.push(Item { path: e.path.clone(), size: e.size, body: Body::Disc(dev.clone(), e.clone()) });
    }
    if let Some(u) = answer {
        f.items.push(Item { path: "/autounattend.xml".into(), size: u.len() as u64, body: Body::Bytes(Arc::new(u.as_bytes().to_vec())) });
    }
    let time = |p: &str| disc.entries.iter().find(|e| e.path == p).and_then(|e| e.modified);
    let times: std::collections::HashMap<&str, Option<i64>> = disc.entries.iter().map(|e| (e.path.as_str(), e.modified)).collect();
    let image_time = image.and_then(|i| time(&i.path));
    let files = f.items.iter().map(|i| File { path: i.path.clone(), size: i.size, time: times.get(i.path.as_str()).copied().unwrap_or(image_time), attributes: 0x20 }).collect();
    let folders: Vec<String> = disc.entries.iter().filter(|e| e.folder).map(|e| e.path.clone()).collect();
    f.tree = Some(Tree::new(files, &folders)?);
    if links > 0 {
        f.notes.push(("links", "warn", format!("FAT32 has no links, so {links} links of the disc don't go to the stick. Most systems start without them."), ""));
    }
    if windows {
        f.notes.push(("bios", "warn", "The stick starts PCs with UEFI. It doesn't start old PCs that have only BIOS.".into(), ""));
    }
    Ok(())
}

/// Some systems look for the name of the disc at the start. A stick with another name does not start then.
fn label_of_start(dev: &dyn Dev, disc: &crate::image::iso::Disc, label: &[u8; 11]) -> Result<(), Stop> {
    let own = disc.label.trim();
    if !needs_label(dev, disc) || String::from_utf8_lossy(label).trim_end() == own {
        return Ok(());
    }
    match mkfat::label(own).is_some_and(|l| String::from_utf8_lossy(&l).trim_end() == own) {
        true => no("label", format!("The start files look for a disc with the name {own}."), "Give the stick this name."),
        false => no("label", format!("The start files look for a disc with the name {own}, and FAT32 can't have this name."), "Write the image as it is, if it permits that."),
    }
}

/// The name of a disc, as its start entries can have it. A space is \x20 there.
pub(super) fn disc_names(own: &str) -> [String; 3] {
    [own.to_string(), own.replace(' ', "\\x20"), own.replace(' ', "_")]
}
/// True when this text has the name of the disc behind a word for a name.
pub(super) fn has_label(t: &str, names: &[String]) -> bool {
    names.iter().any(|n| ["LABEL=", "label=", "--label ", "-l ", "--label '", "-l '", "--label \"", "-l \""].iter().any(|k| t.contains(&format!("{k}{n}"))))
}

/// The start files look for a disc by its name.
pub(super) fn needs_label(dev: &dyn Dev, disc: &crate::image::iso::Disc) -> bool {
    let own = disc.label.trim();
    if own.is_empty() {
        return false;
    }
    let names = disc_names(own);
    disc.entries.iter().filter(|e| !e.folder && !e.link && e.size <= MIB && [".cfg", ".conf"].iter().any(|x| e.path.to_ascii_lowercase().ends_with(x))).any(|e| {
        let mut b = vec![0; e.size as usize];
        read_extents(dev, e, 0, &mut b).is_ok() && has_label(&String::from_utf8_lossy(&b), &names)
    })
}

pub(super) fn wipe(size: u64, more: Vec<(u64, u64)>) -> Stage {
    let list = merge([vec![(0, MIB), (size - MIB, MIB)], more].concat());
    Stage { puts: list.into_iter().map(Put::zeros).collect(), stop: true, forget: true }
}

/// The writes for one disk with this size.
fn place(w: &Wanted, f: &From, size: u64, sector: u64, random: &mut Random) -> Result<Spot, Stop> {
    let size = size - size % sector;
    if size < 4 * MIB {
        return no("size", "The disk is too small.", "Choose a larger disk.");
    }
    match &w.what {
        What::Windows { label, gpt, .. } | What::Files { label, gpt } => place_files(f, size, sector, *label, *gpt, random),
        What::Multi(_) => multi::place(f, size, sector, random),
        _ => place_raw(w, f, size, sector, random),
    }
}

fn place_files(f: &From, size: u64, sector: u64, label: [u8; 11], gpt: bool, random: &mut Random) -> Result<Spot, Stop> {
    let tree = f.tree.as_ref().ok_or_else(|| Fail::new("engine", "The plan has no files."))?;
    // the last MiB has the copy of the GPT. FAT32 ends at 2 TiB
    let length = (size - 2 * MIB).min((2 << 40) - 2 * MIB) / MIB * MIB;
    let shape = mkfat::shape(sector, length, 0)?;
    let mut id = [0; 8];
    random(&mut id)?;
    let v = tree.fill(&shape, MIB / sector, id[..4].try_into().unwrap_or_default(), Some(label))?;
    let entry = Entry { n: 1, start: MIB, length, type_guid: guid_of(DATA).unwrap_or_default(), guid: new_guid(random)?, name: "Start".into(), mbr_type: 0x0C, ..Default::default() };
    let table = if gpt {
        let lists = Gpt::list_sectors(128, 128, sector);
        let g = Gpt { disk_guid: new_guid(random)?, count: 128, size: 128, first: 2 + lists, last: size / sector - lists - 2, entries: vec![entry] };
        g.new_disk(size, sector, &[])
    } else {
        let signature = u32::from_le_bytes(id[4..].try_into().unwrap_or_default()).max(1);
        vec![vec![(0, tables::mbr_sector(sector, &[], signature, &[entry]))]]
    };
    let cluster = shape.per * sector;
    let mut last = vec![Stage::of(vec![Put::new(MIB, v.boot.clone())])];
    last.extend(table.into_iter().map(|s| Stage::of(s.into_iter().map(|(at, b)| Put::new(at, b)).collect())));
    let puts = v.puts.into_iter().map(|p| Put { at: p.at + MIB, data: p.data }).collect();
    let total: u64 = f.items.iter().map(|i| i.size).sum();
    Ok(Spot {
        wipe: wipe(size, vec![(MIB, MIB), (length, MIB)]),
        at: v.at.iter().map(|a| a + MIB).collect(),
        pads: f.items.iter().map(|i| i.size.next_multiple_of(cluster) - i.size).collect(),
        after: vec![Stage { puts, stop: true, forget: false }],
        last,
        parts: vec![Out1 { number: 1, start: MIB, length, min: v.used, fs: Some("fat32"), fs_size: shape.volume() }],
        steps: vec![("wipe", 0, 0, size), ("partition", 1, MIB, length), ("files", 1, MIB, total), ("check", 1, MIB, total), ("table", 0, 0, MIB)],
        min: (MIB + v.used + 2 * MIB).max(mkfat::smallest(sector, 0) + 2 * MIB),
        fats: vec![NewFat { start: MIB, length, boot: v.boot, items: 0..f.items.len() }],
    })
}

fn place_raw(w: &Wanted, f: &From, size: u64, sector: u64, random: &mut Random) -> Result<Spot, Stop> {
    if sector != SECTOR {
        return no("sector", "The disk has sectors of 4096 bytes. This image works only on a disk with 512 bytes.", "Choose another disk.");
    }
    let image = f.size.next_multiple_of(SECTOR);
    if image > size {
        return no("size", format!("The disk is too small. The image needs {image} bytes."), "Choose a larger disk.");
    }
    let mut spot = Spot { wipe: wipe(size, Vec::new()), at: vec![0], pads: vec![image - f.size], min: image, ..Default::default() };
    spot.steps = vec![("wipe", 0, 0, size), ("image", 0, 0, f.size), ("check", 0, 0, f.size)];
    let start: Arc<dyn Dev> = Arc::new(Start { data: f.head.clone(), size: f.size });
    let t = table::read(&*start);
    let parts = t.partitions(&*start);
    let mut add = None;
    if let (What::Linux { persist, .. }, Some(p)) = (&w.what, &f.persist) {
        // behind the image and all its partitions
        let ends = parts.iter().map(|p| p.start + p.length).max().unwrap_or(0).max(image);
        let at = ends.next_multiple_of(MIB);
        let room = (size - MIB).saturating_sub(at) / MIB * MIB;
        let mut length = if *persist == 0 { room } else { persist.next_multiple_of(MIB) };
        if t.style == Style::Mbr {
            length = length.min(((1 << 32) * SECTOR).saturating_sub(at + MIB) / MIB * MIB);
        }
        if length < mkext4::LEAST || length > room || *persist > length {
            return no("size", format!("The disk has {room} bytes for changes behind the image. At least {} bytes are necessary.", (*persist).max(mkext4::LEAST)), "Choose a larger disk or less space for changes.");
        }
        let (uuid, seed, guid) = (new_guid(random)?, new_guid(random)?, new_guid(random)?);
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs()) as u32;
        let file = (p.label == "persistence").then_some(mkext4::Small { name: "persistence.conf", text: b"/ union\n" });
        let puts = mkext4::make(length, &mkext4::Wanted { label: &p.label, uuid, hash_seed: seed, now, file })?;
        spot.after.push(Stage { puts: vec![Put::zeros((at, MIB)), Put::zeros((at + length - MIB, MIB))], stop: true, forget: false });
        spot.after.push(Stage { puts: puts.into_iter().map(|p| Put { at: p.at + at, data: p.data }).collect(), stop: true, forget: false });
        spot.min = at + mkext4::LEAST + MIB;
        add = Some(Entry { start: at, length, type_guid: guid_of(LINUX).unwrap_or_default(), guid, name: p.label.clone(), mbr_type: 0x83, ..Default::default() });
    }
    let mut head = f.head.clone();
    let (backup, number) = refit(&mut head, &t, size, add.as_ref())?;
    if let Some(a) = add {
        spot.parts.push(Out1 { number, start: a.start, length: a.length, min: a.length, fs: Some("ext4"), fs_size: a.length });
        spot.steps.push(("persist", number, a.start, a.length));
    }
    if let Some((at, _)) = f.pi {
        let n = parts.iter().find(|p| p.start == at).map_or(0, |p| p.n);
        spot.steps.push(("first_start", n, at, 0));
    }
    spot.parts.extend(parts.iter().map(|p| Out1 { number: p.n, start: p.start, length: p.length, min: p.length, fs: None, fs_size: 0 }));
    spot.parts.sort_by_key(|p| p.start);
    spot.parts.truncate(128);
    spot.steps.push(("table", 0, 0, head.len() as u64));
    // sector 0 last: no system sees a table before it is complete
    let rest = head.split_off(SECTOR as usize);
    spot.last = vec![Stage::of(if rest.is_empty() { backup } else { backup.into_iter().chain([Put::new(SECTOR, rest)]).collect() }), Stage::of(vec![Put::new(0, head)])];
    Ok(spot)
}

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}

/// Makes the partition table of an image fit to a larger disk: the copy of the GPT goes to the end of the disk. `add`: one more partition.
/// The result: the copy, and the number of the new partition. A damaged GPT stays as it is, and so does one with a partition at the place of
/// the copy.
fn refit(head: &mut [u8], t: &table::Table, size: u64, add: Option<&Entry>) -> Result<(Vec<Put>, u32), Stop> {
    let full = || no("persist", "The partition table of the image has no space for one more partition.", "Write the image without space for changes.");
    let last = size / SECTOR - 1;
    let mut number = 0;
    let mut puts = Vec::new();
    let gpt = t.main.as_ref().filter(|g| {
        let h = &g.header;
        let list = h.entries_lba * SECTOR + u64::from(h.entry_count) * u64::from(h.entry_size);
        let copy = last - (u64::from(h.entry_count) * u64::from(h.entry_size)).div_ceil(SECTOR).min(last);
        g.ok() && list <= head.len() as u64 && h.entries_lba >= 2 && g.entries.iter().all(|e| e.last_lba < copy)
    });
    let mbr = t.mbr.as_ref();
    let protective = mbr.is_some_and(|m| m.entries.iter().any(|e| e.kind == 0xEE));
    if let Some(g) = gpt {
        let h = &g.header;
        let list = h.entries_lba as usize * SECTOR as usize;
        let (count, each) = (h.entry_count as usize, h.entry_size as usize);
        if let Some(a) = add {
            let Some(i) = (0..count).find(|i| head[list + i * each..][..16] == [0; 16]) else { return full() };
            let e = &mut head[list + i * each..][..each];
            e.fill(0);
            put(e, 0, &a.type_guid);
            put(e, 16, &a.guid);
            put(e, 32, &(a.start / SECTOR).to_le_bytes());
            put(e, 40, &((a.start + a.length) / SECTOR - 1).to_le_bytes());
            for (i, c) in a.name.encode_utf16().take(36).enumerate() {
                put(e, 56 + i * 2, &c.to_le_bytes());
            }
            number = i as u32 + 1;
        }
        let sectors = ((count * each) as u64).div_ceil(SECTOR);
        let entries = head[list..list + count * each].to_vec();
        let crc = table::crc32(&entries);
        let len = h.header_size as usize;
        let mut header = head[SECTOR as usize..2 * SECTOR as usize].to_vec();
        let seal = |b: &mut [u8]| {
            b[16..20].fill(0);
            let crc = table::crc32(&b[..len]);
            put(b, 16, &crc.to_le_bytes());
        };
        put(&mut header, 32, &last.to_le_bytes());
        put(&mut header, 48, &(last - sectors - 1).to_le_bytes());
        put(&mut header, 88, &crc.to_le_bytes());
        seal(&mut header);
        put(head, SECTOR as usize, &header);
        put(&mut header, 24, &last.to_le_bytes());
        put(&mut header, 32, &1u64.to_le_bytes());
        put(&mut header, 72, &(last - sectors).to_le_bytes());
        seal(&mut header);
        let mut copy = entries;
        copy.resize((sectors * SECTOR) as usize, 0);
        copy.extend(header);
        puts.push(Put::new((last - sectors) * SECTOR, copy));
        // one protective partition covers the disk
        let used: Vec<usize> = (0..4).filter(|i| head[450 + i * 16] != 0).collect();
        if let [one] = used[..] {
            if head[450 + one * 16] == 0xEE && u32le(head, 454 + one * 16) == 1 {
                put(head, 458 + one * 16, &u32::try_from(last).unwrap_or(u32::MAX).to_le_bytes());
            }
        }
    }
    if let Some(a) = add.filter(|_| !(gpt.is_some() && protective)) {
        // Linux reads the MBR
        if mbr.is_none() || protective || mbr.is_some_and(|m| !m.logical.is_empty()) {
            return full();
        }
        let Some(i) = (0..4).find(|i| head[446 + i * 16..462 + i * 16] == [0; 16]) else { return full() };
        let new = tables::mbr_sector(SECTOR, &[], 0, &[Entry { n: i as u32 + 1, ..a.clone() }]);
        put(head, 446 + i * 16, &new[446 + i * 16..462 + i * 16]);
        number = i as u32 + 1;
    }
    Ok((puts, number))
}

/// The start that the stick gets from this operation.
fn boot_of<'a>(w: &Wanted, f: &'a From) -> &'a media::Boot {
    f.info.by_files.as_ref().filter(|_| w.files()).unwrap_or(&f.info.boot)
}

fn make(sys: &dyn Sys, req: &Request, w: &Wanted, control: &Control, out: &Out) -> Result<Plan, Fail> {
    let mut plan = Plan { checks: Vec::new(), from: None, spots: Vec::new() };
    // the identities first: the read of the file can be long
    let mut disks: Vec<(&DiskReq, Facts)> = Vec::new();
    let paths: Vec<_> = w.sources().into_iter().map(|p| p.to_string_lossy()).collect();
    for (i, d) in req.targets.iter().enumerate() {
        let (f, _) = plan::prove(sys, d)?;
        let same = |o: &DiskReq, of: &Facts| sys.same(&o.path, &d.path) || f.serials.iter().any(|s| !s.is_empty() && of.serials.contains(s)) && of.model == f.model && of.size == f.size;
        if disks.iter().any(|(o, of)| same(o, of)) {
            plan.check(i, "twice", "fail", "A target is in the list two times.", "");
        }
        if f.twin {
            plan.check(i, "unique", "fail", "Another disk has the same identity, so Conqueror can't tell them apart.", "Disconnect one of them.");
        }
        if f.read_only {
            plan.check(i, "read_only", "fail", "The disk is write-protected.", "");
        }
        if f.system {
            plan.check(i, "system_disk", "fail", "This is the disk of the running system, or it has its page file.", "Choose another disk.");
        }
        if paths.iter().any(|path| sys.same(path, &d.path) || !sys.holds(path, &d.path).is_empty()) {
            plan.check(i, "image_here", "fail", "The image is on the target.", "Copy the image to another disk first.");
        }
        for m in f.mounted.iter().filter(|m| !f.system && overlap((0, f.size), (m.start, m.length))) {
            match sys.free_target(&d.path, m) {
                Ok(text) => plan.check(i, "mounted", "warn", text, ""),
                Err(_) => plan.check(i, "mounted", "fail", format!("{} is in use.", m.name), "Close the programs that use it, or unmount it."),
            }
        }
        disks.push((d, f));
    }
    let from = match prepare(w, req, control, out) {
        Ok(f) => f,
        Err(Stop::No { id, detail, fix }) => {
            plan.check(0, id, "fail", detail, &fix);
            return Ok(plan);
        }
        Err(Stop::Fail(e)) => return Err(e),
    };
    let b = boot_of(w, &from);
    let fine = b.uefi || b.bios || from.pi.is_some() || from.info.kind == "pi";
    let ways = match (b.uefi, b.bios) {
        (true, true) => "UEFI and BIOS",
        (true, false) => "UEFI",
        _ => "BIOS",
    };
    let detail = match fine {
        true if b.uefi || b.bios => format!("The stick starts PCs with {ways}."),
        true => "The disk starts a Raspberry Pi.".into(),
        false => "Conqueror found nothing in this image that starts a PC.".into(),
    };
    plan.check(0, "start", if fine { "ok" } else { "warn" }, detail, "");
    // `media_multi` tells which of its systems have none
    if b.uefi && !b.secure && from.vols.is_empty() {
        plan.check(0, "secure", "warn", "The start file has no signature of Microsoft.", "Turn off Secure Boot to start from the stick.");
    }
    for (id, status, detail, fix) in &from.notes {
        plan.check(0, id, status, detail.clone(), fix);
    }
    for (i, (d, _)) in disks.iter().enumerate() {
        let mut count = 0u64;
        let mut dummy = |b: &mut [u8]| {
            count += 1;
            b.fill(0);
            let n = b.len().min(8);
            b[..n].copy_from_slice(&count.to_le_bytes()[..n]);
            Ok(())
        };
        match place(w, &from, d.expect.size, u64::from(d.expect.sector), &mut dummy) {
            Ok(s) => {
                if s.ranges(&from).last().is_some_and(|r| r.0 + r.1 > d.expect.size) {
                    return Err(Fail::new("engine", "The plan has a write behind the end of the disk."));
                }
                plan.spots.push(s);
            }
            Err(Stop::No { id, detail, fix }) => {
                plan.check(i, id, "fail", detail, &fix);
                plan.spots.push(Spot::default());
            }
            Err(Stop::Fail(e)) => return Err(e),
        }
    }
    plan.from = Some(from);
    Ok(plan)
}

/// The event `plan`.
pub fn plan_json(sys: &dyn Sys, req: &Request, w: &Wanted, control: &Control, out: &Out) -> Result<Value, Fail> {
    let p = make(sys, req, w, control, out)?;
    let steps = p.spots.first().map(|s| &s.steps[..]).unwrap_or_default();
    let one = |(i, p): (usize, &Out1)| json!({"target": i, "from": 0, "number": p.number, "start": p.start, "length": p.length, "min": p.min, "fs": p.fs});
    let f = p.from.as_ref();
    Ok(json!({
        "op": w.name,
        "plan": p.hash(req, w),
        "can_apply": p.checks.iter().all(|c| c.1.status != "fail"),
        "loses_data": true,
        "method": if w.files() { "files" } else { "raw" },
        "size": f.map(|f| f.items.iter().map(|i| i.size).sum::<u64>()),
        "start": f.map(|f| boot_of(w, f).json()),
        "persist": f.and_then(|f| f.persist.as_ref()).map(|p| json!({"label": p.label, "word": p.word, "added": p.patched})),
        "first_start": f.and_then(|f| f.pi).map(|p| p.1.name()),
        "steps": steps.iter().enumerate().map(|(i, s)| json!({"n": i + 1, "kind": s.0, "partition": s.1, "to": s.2, "length": s.3})).collect::<Vec<_>>(),
        "parts": p.spots.iter().enumerate().flat_map(|(i, s)| s.parts.iter().map(move |p| (i, p))).map(one).collect::<Vec<_>>(),
        "min": p.spots.iter().map(|s| s.min).max(),
        "checks": p.checks.iter().map(|(i, c)| json!({"target": i, "id": c.id, "status": c.status, "detail": c.detail, "fix": c.fix})).collect::<Vec<_>>(),
    }))
}

type Hash = [u8; 32];

enum Msg {
    /// (item, offset in the item, bytes)
    Data(usize, u64, Arc<Vec<u8>>),
    End,
}

/// Reads all items one time and gives them to the writers. A writer that is gone gets nothing more. The result: the hash of each MiB.
fn read_all(f: &From, control: &Control, mut to: Vec<Option<SyncSender<Msg>>>, hashes: &OnceLock<Vec<Vec<Hash>>>) -> Result<(), Fail> {
    let mut all = Vec::with_capacity(f.items.len());
    for (n, i) in f.items.iter().enumerate() {
        let mut own = Vec::with_capacity(i.size.div_ceil(CHUNK) as usize);
        let mut stream: Option<Box<dyn Read + Send>> = if matches!(i.body, Body::Stream) { Some(f.stream.reader()?) } else { None };
        let mut at = 0;
        while at < i.size {
            control.go()?;
            let mut b = vec![0; CHUNK.min(i.size - at) as usize];
            match (&i.body, &mut stream) {
                (Body::Stream, Some(s)) => {
                    if fill(&mut **s, &mut b).map_err(read_fail)? != b.len() {
                        return Err(Fail::new("damaged", "The image ends too early."));
                    }
                    overlay(&f.edits, at, &mut b);
                    if at == 0 && b[..] != f.head[..b.len()] {
                        return Err(Fail::new("changed", "The file changed since the plan. Make a new plan."));
                    }
                }
                (Body::Disc(dev, e), _) => {
                    read_extents(&**dev, e, at, &mut b).map_err(|e| Fail::new("read", format!("The file can't be read: {}", e.text)))?;
                }
                (Body::Bytes(d), _) => b = d[at as usize..at as usize + b.len()].to_vec(),
                (Body::Set(segs), _) => read_segs(segs, &f.set.as_ref().ok_or_else(|| Fail::new("engine", "The plan has no Windows image."))?.view, at, &mut b)?,
                (Body::Stream, None) => return Err(Fail::new("engine", "The plan has no image.")),
            }
            own.push(Hash::from(Sha256::digest(&b)));
            let b = Arc::new(b);
            let len = b.len() as u64;
            for t in &mut to {
                if t.as_ref().is_some_and(|s| s.send(Msg::Data(n, at, b.clone())).is_err()) {
                    *t = None;
                }
            }
            if to.iter().all(Option::is_none) {
                return Ok(());
            }
            at += len;
        }
        if let Some(s) = &mut stream {
            // the checksum of a packed file is behind its last byte
            if fill(&mut **s, &mut [0]).map_err(read_fail)? != 0 {
                return Err(Fail::new("changed", "The file changed since the plan. Make a new plan."));
            }
        }
        all.push(own);
    }
    let _ = hashes.set(all);
    for t in to.iter().flatten() {
        let _ = t.send(Msg::End);
    }
    Ok(())
}

/// Joins small writes that follow each other.
struct Joined<'a> {
    fence: &'a Fence,
    at: u64,
    buf: Aligned,
    used: usize,
}
impl Joined<'_> {
    fn push(&mut self, mut at: u64, mut data: &[u8]) -> Result<(), Fail> {
        while !data.is_empty() {
            if self.used > 0 && (at != self.at + self.used as u64 || self.used == self.buf.len()) {
                self.flush()?;
            }
            if self.used == 0 {
                self.at = at;
            }
            let n = data.len().min(self.buf.len() - self.used);
            self.buf[self.used..self.used + n].copy_from_slice(&data[..n]);
            self.used += n;
            at += n as u64;
            data = &data[n..];
        }
        Ok(())
    }
    fn flush(&mut self) -> Result<(), Fail> {
        if self.used > 0 {
            self.fence.write(self.at, &self.buf[..self.used])?;
            self.used = 0;
        }
        Ok(())
    }
}

/// The disk behind a fence as a device that others can keep. `boot`: a sector that is not on the disk yet, with its place.
struct Held {
    fence: Arc<Fence>,
    start: u64,
    length: u64,
    boot: Vec<u8>,
}
impl Dev for Held {
    fn size(&self) -> u64 {
        self.length
    }
    fn sector(&self) -> u32 {
        self.fence.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> std::io::Result<()> {
        offset.checked_add(buf.len() as u64).filter(|e| *e <= self.length).ok_or(std::io::ErrorKind::UnexpectedEof)?;
        buf.copy_from_slice(&self.fence.read(self.start + offset, buf.len()).map_err(|e| std::io::Error::other(e.text))?);
        if offset < self.boot.len() as u64 {
            let n = (self.boot.len() - offset as usize).min(buf.len());
            buf[..n].copy_from_slice(&self.boot[offset as usize..offset as usize + n]);
        }
        Ok(())
    }
}

/// An item on a disk. Each MiB is compared with its hash when it is read.
struct Placed<'a> {
    fence: &'a Fence,
    at: u64,
    size: u64,
    hashes: &'a [Hash],
    /// The last MiB, and which ones were read.
    have: Mutex<(u64, Vec<u8>, Vec<bool>)>,
}
impl<'a> Placed<'a> {
    fn new(fence: &'a Fence, at: u64, size: u64, hashes: &'a [Hash]) -> Placed<'a> {
        Placed { fence, at, size, hashes, have: Mutex::new((u64::MAX, Vec::new(), vec![false; hashes.len()])) }
    }
    /// The bytes of a MiB.
    fn chunk(&self, i: u64) -> Result<Vec<u8>, Fail> {
        let len = CHUNK.min(self.size - i * CHUNK) as usize;
        let at = self.at + i * CHUNK;
        let mut b = self.fence.read(at, len.next_multiple_of(self.fence.sector() as usize))?.to_vec();
        b.truncate(len);
        if Hash::from(Sha256::digest(&b)) != self.hashes[i as usize] {
            return Err(Fail::new("verify", format!("The check failed: the target gives other data at {at}.")));
        }
        Ok(b)
    }
    /// The numbers of the MiBs that nobody read.
    fn rest(&self) -> Vec<u64> {
        let h = self.have.lock().unwrap_or_else(|e| e.into_inner());
        (0..h.2.len() as u64).filter(|i| !h.2[*i as usize]).collect()
    }
}
impl Dev for Placed<'_> {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        1
    }
    fn read_at(&self, mut offset: u64, mut buf: &mut [u8]) -> std::io::Result<()> {
        offset.checked_add(buf.len() as u64).filter(|e| *e <= self.size).ok_or(std::io::ErrorKind::UnexpectedEof)?;
        let mut h = self.have.lock().unwrap_or_else(|e| e.into_inner());
        while !buf.is_empty() {
            let i = offset / CHUNK;
            if h.0 != i {
                h.1 = self.chunk(i).map_err(|e| std::io::Error::other(e.text))?;
                h.0 = i;
                h.2[i as usize] = true;
            }
            let skip = (offset - i * CHUNK) as usize;
            let n = (h.1.len() - skip).min(buf.len());
            buf[..n].copy_from_slice(&h.1[skip..skip + n]);
            offset += n as u64;
            buf = &mut buf[n..];
        }
        Ok(())
    }
}

/// What all writers share.
struct Shared<'a> {
    sys: &'a dyn Sys,
    w: &'a Wanted,
    from: &'a From,
    control: &'a Control,
    out: &'a Out,
    hashes: OnceLock<Vec<Vec<Hash>>>,
    /// True: one disk gave a Windows image with the right content. The other ones have the same bytes.
    deep: Mutex<bool>,
}

struct Result1 {
    written: u64,
    reread: bool,
    boot: Value,
}

/// Reads the content back and compares it. The split Windows image is also unpacked on one disk.
fn check_content(s: &Shared, fence: &Fence, spot: &Spot, check: &mut Progress, before: u64) -> Result<(), Fail> {
    let f = s.from;
    let hashes = s.hashes.get().ok_or_else(|| Fail::new("engine", "The hashes are missing."))?;
    let mut done = before;
    let own = |n: usize| Placed::new(fence, spot.at[n], f.items[n].size, &hashes[n]);
    let mut set = f.set.as_ref().map(|x| x.items.clone()).unwrap_or(0..0);
    let mut later = false;
    if let Some(x) = &f.set {
        // one disk does it, and the other ones wait at the end for its answer
        match s.deep.try_lock() {
            Ok(mut good) if !*good => {
                deep(s, x, &own, &mut |n| {
                    done += n;
                    check.at(done);
                })?;
                *good = true;
            }
            _ => later = true,
        }
    }
    if later {
        set = 0..0;
    }
    for n in 0..f.items.len() {
        if set.contains(&n) {
            continue;
        }
        let p = own(n);
        for i in 0..hashes[n].len() as u64 {
            s.control.go()?;
            // the start of a raw image is not on the disk yet
            if !(matches!(f.items[n].body, Body::Stream) && i == 0) {
                p.chunk(i)?;
            }
            done += CHUNK.min(f.items[n].size - i * CHUNK);
            check.at(done);
        }
    }
    if let (true, Some(x)) = (later, &f.set) {
        let mut good = s.deep.lock().unwrap_or_else(|e| e.into_inner());
        if !*good {
            deep(s, x, &own, &mut |_| ())?;
            *good = true;
        }
    }
    Ok(())
}

/// Opens the split Windows image on a disk and compares each file in it with its hash.
fn deep<'a>(s: &Shared, set: &Set, own: &dyn Fn(usize) -> Placed<'a>, told: &mut dyn FnMut(u64)) -> Result<(), Fail> {
    let parts: Vec<Placed> = set.items.clone().map(own).collect();
    let wims = parts.iter().map(|p| wim::open(p)).collect::<Result<Vec<_>, _>>()?;
    wim::check_set(&set.whole, &wims)?;
    for (p, w) in parts.iter().zip(&wims) {
        for e in &w.entries {
            s.control.go()?;
            w.check(p, e, &mut |n| {
                told(n);
                s.control.go()
            })
            .map_err(|e| if e.code == "io" { Fail::new("verify", format!("The check of the Windows image failed: {}", e.text)) } else { e })?;
        }
        for i in p.rest() {
            s.control.go()?;
            p.chunk(i)?;
        }
    }
    Ok(())
}

/// Reads the new file system and compares its files with the plan: names, sizes and places.
fn check_files(f: &From, fence: &Arc<Fence>, spot: &Spot, NewFat { start, length, boot, items }: &NewFat) -> Result<(), Fail> {
    let wrong = |what: &str| Fail::new("verify", format!("The check failed: the new file system has a wrong entry: {what}."));
    let v = Fat::open(Arc::new(Held { fence: fence.clone(), start: *start, length: *length, boot: boot.clone() }))?;
    let mut want: std::collections::HashMap<&str, usize> = f.items.iter().enumerate().filter(|(n, _)| items.contains(n)).map(|(n, i)| (i.path.as_str(), n)).collect();
    v.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
        if e.folder {
            return Ok(());
        }
        let n = want.remove(e.path.as_str()).ok_or_else(|| wrong(&e.path))?;
        let one = e.size == f.items[n].size && (e.size == 0 || e.pieces() == 1 && e.extents[0].offset == Some(spot.at[n] - start));
        if one { Ok(()) } else { Err(wrong(&e.path)) }
    })?;
    match want.keys().next() {
        Some(p) => Err(wrong(p)),
        None => Ok(()),
    }
}

/// The work on one disk.
fn one_target(s: &Shared, d: &DiskReq, planned: &Spot, index: usize, rx: Receiver<Msg>) -> Result<Result1, Fail> {
    let (f, control) = (s.from, s.control);
    let dev = s.sys.open_write(&d.path, d.expect.sector)?;
    // the disk behind this handle, and not only behind the path of the plan
    let facts = s.sys.facts(&d.path)?;
    plan::known(&facts, &d.expect)?;
    // the read of the file can be long, so the system can use the disk by now
    if facts.system || facts.twin || dev.size() != d.expect.size || dev.sector() != d.expect.sector || tables::layout_hash(&Reading(&*dev))? != d.expect.layout {
        return Err(Fail::new("identity", "The target changed while the job started."));
    }
    let ranges = planned.ranges(f);
    let fence = Arc::new(Fence::new(dev, ranges.clone()));
    fence.lock(&[(0, fence.size())])?;
    // with real random numbers
    let spot = place(s.w, f, d.expect.size, u64::from(d.expect.sector), &mut |b| s.sys.random(b))?;
    if spot.ranges(f) != ranges {
        return Err(Fail::new("changed", "The disk changed since the plan. Make a new plan."));
    }
    let content: u64 = f.items.iter().map(|i| i.size).sum();
    let mut copy = Progress::new(s.out, "copy", spot.stages() + content, Some(index));
    let mut check = Progress::new(s.out, "check", spot.stages() + content, Some(index));
    control.go()?;
    let mut done = write_stage(&fence, &spot.wipe, control, &mut copy, &mut check, 0)?;
    fence.forget()?;

    let mut to = Joined { fence: &fence, at: 0, buf: Aligned::new(CHUNK as usize), used: 0 };
    let zeros = vec![0u8; spot.pads.iter().copied().max().unwrap_or(0) as usize];
    let before = done;
    loop {
        // the reader is gone without an end: it has the reason
        let Ok(m) = rx.recv() else { return Err(Fail::new("reader", "The file can't be read.")) };
        control.go()?;
        let Msg::Data(n, off, data) = m else { break };
        let (at, item) = (spot.at[n] + off, &f.items[n]);
        if !(matches!(item.body, Body::Stream) && off == 0) {
            to.push(at, &data)?;
        }
        let end = off + data.len() as u64;
        // the rest of a short image is in its head already
        if end == item.size && !(matches!(item.body, Body::Stream) && off == 0) {
            to.push(at + data.len() as u64, &zeros[..spot.pads[n] as usize])?;
        }
        done += data.len() as u64;
        copy.at(done);
    }
    to.flush()?;
    fence.flush()?;
    check_content(s, &fence, &spot, &mut check, before)?;
    for stage in &spot.after {
        done += write_stage(&fence, stage, control, &mut copy, &mut check, done)?;
    }
    for fat in &spot.fats {
        check_files(f, &fence, &spot, fat)?;
    }
    if let (Some((at, _)), What::Pi(settings)) = (f.pi, &s.w.what) {
        done += first_start(s, &fence, at, settings, &mut copy, &mut check, done)?;
    }
    control.go()?;
    for stage in &spot.last {
        done += write_stage(&fence, stage, control, &mut copy, &mut check, done)?;
    }
    let whole: Arc<dyn Dev> = Arc::new(Held { fence: fence.clone(), start: 0, length: fence.size(), boot: Vec::new() });
    let boot = media::look(&whole).json();
    drop(whole);
    let reread = match fence.reread() {
        Err(e) if e.code == "busy" => {
            event(s.out, "warning", json!({"target": index, "message": e.text}));
            false
        }
        r => r.map(|()| true)?,
    };
    Ok(Result1 { written: done, reread, boot })
}

/// Puts the settings of the first start into the start partition on the stick.
fn first_start(s: &Shared, fence: &Arc<Fence>, at: u64, settings: &pi::Settings, copy: &mut Progress, check: &mut Progress, before: u64) -> Result<u64, Fail> {
    if settings.is_empty() {
        return Ok(0);
    }
    let dev: Arc<dyn Dev> = Arc::new(Held { fence: fence.clone(), start: 0, length: fence.size(), boot: Vec::new() });
    let v = media::fat::Volume::open(dev, at).ok_or_else(|| Fail::new("verify", "The start partition of the image can't be read on the stick."))?;
    let mut random = [0; 16];
    s.sys.random(&mut random)?;
    let files = pi::files(pi::way(&v), settings, &pi::salt(&random));
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs()) as i64;
    let puts = fatfill::add(&v, &files, now)?;
    let n = puts.iter().map(Put::len).sum();
    copy.more(n);
    check.more(n);
    let done = write_stage(fence, &Stage { puts, stop: true, forget: false }, s.control, copy, check, before)?;
    for (name, data) in &files {
        let have = v.list(None)?.into_iter().find(|i| i.name.eq_ignore_ascii_case(name)).map(|i| v.read(&i, 0, i.size)).transpose()?;
        if have.as_ref() != Some(data) {
            return Err(Fail::new("verify", format!("The check failed: the file {name} is wrong on the stick.")));
        }
    }
    Ok(done)
}

/// Compares the file with the hash of its maker.
fn compare_sum(stream: &Stream, want: &str, control: &Control, out: &Out) -> Result<(), Fail> {
    let mut progress = Progress::new(out, "hash", stream.file_size, None);
    let mut h = Sha256::new();
    let mut from = stream.file_bytes();
    let mut b = vec![0; CHUNK as usize];
    let mut done = 0;
    loop {
        control.go()?;
        let n = fill(&mut from, &mut b).map_err(|e| Fail::new("read", format!("The file can't be read: {e}")))?;
        if n == 0 {
            break;
        }
        h.update(&b[..n]);
        done += n as u64;
        progress.at(done);
    }
    if tables::hex(&h.finalize()) != want {
        return Err(Fail::check("sha256", "The file doesn't have the expected SHA-256. It is damaged or it isn't the original. Nothing was written."));
    }
    Ok(())
}

/// The plan again, then the work on all disks at the same time. A disk that fails leaves the others in work.
pub fn apply(sys: &dyn Sys, req: &Request, w: &Wanted, control: &Control, out: &Out) -> Result<Value, Fail> {
    let start = Instant::now();
    let plan = make(sys, req, w, control, out)?;
    if plan.hash(req, w) != req.plan {
        return Err(Fail::new("changed", "The disks, the file or the choices changed since the plan. Make a new plan."));
    }
    if let Some((_, c)) = plan.checks.iter().find(|c| c.1.status == "fail") {
        return Err(Fail::check(c.id, c.detail.clone()));
    }
    let from = plan.from.as_ref().ok_or_else(|| Fail::new("engine", "The plan has no source."))?;
    if let Some(want) = &w.sha256 {
        compare_sum(&from.stream, want, control, out)?;
    }
    for (stream, want) in &from.more {
        if let Some(want) = want {
            compare_sum(stream, want, control, out)?;
        }
    }
    control.go()?;
    let shared = Shared { sys, w, from, control, out, hashes: OnceLock::new(), deep: Mutex::new(false) };
    let fault = || Fail::new("engine", "The writer had a fault. The target may be incomplete.");
    let (read, results) = std::thread::scope(|t| {
        let mut to = Vec::new();
        let mut threads = Vec::new();
        for (i, d) in req.targets.iter().enumerate() {
            let (tx, rx) = sync_channel(QUEUE);
            to.push(Some(tx));
            let (shared, spot) = (&shared, &plan.spots[i]);
            threads.push(t.spawn(move || {
                let run = std::panic::AssertUnwindSafe(|| one_target(shared, d, spot, i, rx));
                let r = std::panic::catch_unwind(run).unwrap_or_else(|_| Err(fault()));
                if let Some(e) = r.as_ref().err().filter(|e| e.code != "stopped" && e.code != "reader") {
                    event(out, "warning", json!({"target": i, "message": e.text.split('\u{0}').next()}));
                }
                r
            }));
        }
        let run = std::panic::AssertUnwindSafe(|| read_all(from, control, to, &shared.hashes));
        let read = std::panic::catch_unwind(run).unwrap_or_else(|_| Err(fault()));
        let results: Vec<Result<Result1, Fail>> = threads.into_iter().map(|t| t.join().unwrap_or_else(|_| Err(fault()))).collect();
        (read, results)
    });
    if results.iter().any(|r| r.as_ref().is_err_and(|e| e.code == "stopped")) {
        return Err(Fail::stopped());
    }
    read?;
    if let (true, Some(Err(e))) = (results.iter().all(Result::is_err), results.first()) {
        return Err(e.clone());
    }
    let targets: Vec<Value> = results
        .iter()
        .zip(&plan.spots)
        .zip(&req.targets)
        .map(|((r, s), d)| match r {
            Ok(r) => {
                let parts: Vec<Value> = s.parts.iter().map(|p| json!({"from": 0, "number": p.number, "start": p.start, "length": p.length, "fs": p.fs, "fs_size": p.fs_size})).collect();
                json!({"path": d.path, "written": true, "checked": true, "parts": parts, "reread": r.reread, "start": r.boot})
            }
            Err(e) => json!({"path": d.path, "written": false, "checked": false, "failed": {"code": e.code, "message": e.text.split('\u{0}').next()}}),
        })
        .collect();
    let written: u64 = results.iter().flatten().map(|r| r.written).sum();
    Ok(json!({"seconds": start.elapsed().as_secs(), "written": written, "checked": results.iter().all(Result::is_ok), "sha256": w.sha256, "bad": [], "targets": targets}))
}
