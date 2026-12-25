//! The operations of the images. `ConquerorDisk image` has all of them; `serve` has the three that read a disk.
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::sync::Arc;
use std::time::Instant;

use serde_json::{json, Map, Value};
use zeroize::Zeroizing;

use super::make::{self, Source, Target};
use super::source::{self, Overlay};
use super::{browse, chain, cqimg, diff, hex, iso, protect, prune, udf, vdisk, verify, Shared, Spec};
use crate::job::{DiskRef, Fail, Job};
use crate::sys;

pub type Run = fn(&Job) -> Result<Value, Fail>;

/// The one place that knows the operations. In `serve` mode only those for a disk as the source are there.
pub fn operation(name: &str, serve: bool) -> Option<Run> {
    Some(match (name, serve) {
        ("image_info", _) => info,
        ("image_make", false) => |j| make_image(j, false),
        ("image_make", true) => |j| make_image(j, true),
        ("image_compare", false) => |j| compare(j, false),
        ("image_compare", true) => |j| compare(j, true),
        (_, true) => return None,
        ("image_verify", _) => run_verify,
        ("image_join", _) => join,
        ("image_prune_plan", _) => |j| prune_images(j, false),
        ("image_prune", _) => |j| prune_images(j, true),
        ("image_protect", _) => run_protect,
        ("image_diff", _) => run_diff,
        ("image_list", _) => list,
        ("image_extract", _) => extract,
        ("vdisk_new", _) => vdisk_new,
        ("vdisk_resize", _) => vdisk_resize,
        ("vdisk_compact", _) => vdisk_compact,
        ("iso_make", _) => iso_make,
        ("iso_read", _) => iso_read,
        _ => return None,
    })
}

fn object<'a>(v: Option<&'a Value>, what: &str, known: &[&str]) -> Result<&'a Map<String, Value>, Fail> {
    let o = v.and_then(Value::as_object).ok_or_else(|| Fail::protocol(format!("{what} is missing.")))?;
    match o.keys().find(|k| !known.contains(&k.as_str())) {
        Some(k) => Err(Fail::protocol(format!("Unknown member of {what}: {k}."))),
        None => Ok(o),
    }
}

fn text<'a>(o: &'a Map<String, Value>, key: &str) -> Result<Option<&'a str>, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(None),
        Some(Value::String(s)) if !s.contains('\0') => Ok(Some(s)),
        _ => Err(Fail::protocol(format!("{key} is not a text."))),
    }
}

fn number(o: &Map<String, Value>, key: &str, default: u64) -> Result<u64, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(default),
        Some(v) => v.as_u64().ok_or_else(|| Fail::protocol(format!("{key} is not a whole number."))),
    }
}

fn flag(o: &Map<String, Value>, key: &str, default: bool) -> Result<bool, Fail> {
    match o.get(key) {
        None | Some(Value::Null) => Ok(default),
        Some(v) => v.as_bool().ok_or_else(|| Fail::protocol(format!("{key} is not true or false."))),
    }
}

fn absolute(path: Option<&str>) -> Result<PathBuf, Fail> {
    let p = Path::new(path.filter(|p| !p.is_empty()).ok_or_else(|| Fail::protocol("A path is missing."))?);
    if !p.is_absolute() {
        return Err(Fail::protocol("A path is not absolute."));
    }
    Ok(p.to_path_buf())
}

fn password(o: &Map<String, Value>) -> Result<Option<Zeroizing<String>>, Fail> {
    Ok(text(o, "password")?.filter(|p| !p.is_empty()).map(|p| Zeroizing::new(p.to_string())))
}

fn spec(v: Option<&Value>, what: &str) -> Result<Spec, Fail> {
    let o = object(v, what, &["path", "format", "password"])?;
    Ok(Spec { path: absolute(text(o, "path")?)?, format: text(o, "format")?.map(str::to_string), password: password(o)? })
}

fn image(job: &Job) -> Result<(Spec, Shared), Fail> {
    let s = spec(job.args.get("image"), "image")?;
    let i = super::open(&s, false)?.into();
    Ok((s, i))
}

/// The image of a request as a device, and its path.
pub(crate) fn image_dev(job: &Job) -> Result<(String, Arc<dyn crate::dev::Dev>), Fail> {
    let (s, i) = image(job)?;
    Ok((s.path.to_string_lossy().into_owned(), Source::image(i).dev))
}

/// A source of `image_make` and `image_compare`: an image, or a disk with its locks.
struct Opened {
    source: Source,
    locks: source::Locks,
    disk: Option<DiskRef>,
    /// The partitions that the request left out are in `source.unused`.
    only: Option<Vec<u32>>,
    /// The partitions whose content is from a snapshot or has a lock.
    settled: Vec<u32>,
}

/// The number of a partition in the table for its number in the request: `numbers` tells where the caller sees each one.
fn by_start(numbers: &[(u32, u64)], parts: &[source::Part], n: u32) -> Result<u32, Fail> {
    if numbers.is_empty() {
        return Ok(n);
    }
    let start = numbers.iter().find(|x| x.0 == n).map(|x| x.1);
    let part = parts.iter().find(|p| Some(p.1) == start);
    part.map(|p| p.0).ok_or_else(|| Fail::new("identity", format!("The disk has no partition at the place of partition {n}. Read the disks again.")))
}

fn disk_ref(v: &Value) -> Result<DiskRef, Fail> {
    let wrong = || Fail::protocol("The disk of the request is not valid.");
    let o = v.as_object().ok_or_else(wrong)?;
    // a file in the place of a disk is for tests: a process with rights refuses it
    crate::serve::disk_ref(o, !sys::elevated()).ok_or_else(wrong)
}

fn open_source(job: &Job, serve: bool, target: Option<&Path>) -> Result<Opened, Fail> {
    let v = job.args.get("source");
    if !v.is_some_and(|v| v.get("disk").is_some()) {
        if serve {
            return Err(Fail::protocol("The source must be a disk."));
        }
        let s = spec(v, "source")?;
        let image: Shared = super::open(&s, false)?.into();
        return Ok(Opened { source: Source::image(image), locks: Default::default(), disk: None, only: None, settled: Vec::new() });
    }
    let o = object(v, "source", &["disk", "parts", "volumes", "numbers", "lock"])?;
    let d = disk_ref(o.get("disk").unwrap_or(&Value::Null))?;
    let mut only = match o.get("parts") {
        None | Some(Value::Null) => None,
        Some(v) => {
            let list = v.as_array().filter(|a| !a.is_empty() && a.len() <= 1024);
            let list = list.and_then(|a| a.iter().map(|n| n.as_u64().and_then(|n| u32::try_from(n).ok())).collect::<Option<Vec<u32>>>());
            Some(list.ok_or_else(|| Fail::protocol("parts is not a list of partition numbers."))?)
        }
    };
    let disk = source::open_disk(&d)?;
    let parts: Vec<source::Part> = browse::partitions(&*disk).iter().map(|p| (p.0, p.1, p.2)).collect();
    let mut numbers = Vec::new();
    for v in o.get("numbers").filter(|v| !v.is_null()).map(|v| v.as_array().filter(|a| a.len() <= 1024).ok_or_else(|| Fail::protocol("numbers is not a list."))).transpose()?.into_iter().flatten() {
        let m = object(Some(v), "a number", &["number", "start"])?;
        let n = u32::try_from(number(m, "number", u64::MAX)?).map_err(|_| Fail::protocol("A partition number is too large."))?;
        numbers.push((n, number(m, "start", u64::MAX)?));
    }
    for n in only.iter_mut().flatten() {
        *n = by_start(&numbers, &parts, *n)?;
    }
    let mut volumes = Vec::new();
    let mut taken = Vec::new();
    for v in o.get("volumes").filter(|v| !v.is_null()).map(|v| v.as_array().filter(|a| a.len() <= 128).ok_or_else(|| Fail::protocol("volumes is not a list."))).transpose()?.into_iter().flatten() {
        let m = object(Some(v), "a volume", &["number", "path"])?;
        let n = u32::try_from(number(m, "number", u64::MAX)?).map_err(|_| Fail::protocol("A partition number is too large."))?;
        let n = by_start(&numbers, &parts, n)?;
        let part = parts.iter().find(|p| p.0 == n).ok_or_else(|| Fail::protocol("A volume names a partition that the disk doesn't have."))?;
        let path = text(m, "path")?.unwrap_or("");
        if taken.contains(&part.0) || !(d.image.is_some() || source::volume_path(path)) {
            return Err(Fail::protocol("The path of a volume is not valid."));
        }
        taken.push(part.0);
        volumes.push((*part, source::open_volume(path, disk.sector())?));
    }
    let lock = flag(o, "lock", true)?;
    let mut locks = source::lock_volumes(&d, &source::to_lock(&parts, &taken, only.as_deref()), lock, target)?;
    let settled = [taken, locks.locked.clone()].concat();
    // the answer has the numbers of the caller
    for n in &mut locks.live {
        let start = parts.iter().find(|p| p.0 == *n).map(|p| p.1);
        *n = numbers.iter().find(|x| Some(x.1) == start).map_or(*n, |x| x.0);
    }
    let dev = if volumes.is_empty() { disk } else { Arc::new(Overlay::new(disk, volumes)?) };
    Ok(Opened { source: Source { dev, image: None, unused: Vec::new() }, locks, disk: Some(d), only, settled })
}

/// What the new image tells about its source.
fn facts(job: &Job, o: &Opened) -> Result<Value, Fail> {
    let dev = &o.source.dev;
    let table = crate::table::read(&**dev);
    let mut disk = json!({"size": dev.size(), "style": table.style.name()});
    let kept = o.source.image.as_ref().map(|i| i.info().meta).filter(|m| !m.is_null());
    match (&o.disk, &kept) {
        (Some(d), _) => {
            disk["model"] = json!(d.model);
            disk["serial"] = json!(d.serial);
        }
        (None, Some(m)) => disk = m.get("disk").cloned().unwrap_or(disk),
        _ => {}
    }
    let computer = std::env::var("COMPUTERNAME").ok().or_else(|| std::fs::read_to_string("/etc/hostname").ok()).unwrap_or_default();
    let areas: Vec<Value> = table.areas(&**dev).iter().take(512).map(|(a, n)| json!([a, n])).collect();
    Ok(json!({"computer": computer.trim(), "disk": disk, "partitions": browse::describe(job, dev)?, "table_areas": areas, "program": concat!("ConquerorDisk ", env!("CARGO_PKG_VERSION"))}))
}

fn info(job: &Job) -> Result<Value, Fail> {
    job.only(&["image"])?;
    let (spec, image) = image(job)?;
    let info = image.info();
    let dev = Source::image(image.clone()).dev_of();
    let style = if info.format == "iso" {
        let label = udf::read_any(&*dev, &mut || job.alive()).map(|d| d.0.label).unwrap_or_default();
        job.row(json!({"number": 0, "start": 0, "length": dev.size(), "fs": "iso9660", "label": label, "used": dev.size(), "type": ""}));
        "none"
    } else {
        for row in browse::describe(job, &dev)? {
            job.row(row);
        }
        crate::table::read(&*dev).style.name()
    };
    let chain = image.chained().map_or(Value::Null, chain::describe);
    let meta = if info.meta.to_string().len() + chain.to_string().len() > 50_000 { Value::Null } else { info.meta };
    Ok(json!({
        "format": info.format, "kind": info.kind, "size": image.size(), "file_size": info.file_size, "parts": info.parts, "block": info.block,
        "sector": image.sector(), "encrypted": info.encrypted, "time": info.time, "meta": meta, "uuid": info.uuid, "parent": info.parent, "style": style, "chain": chain,
        "protected": protect::is_on(&spec.path), "source": image.chained().map(|c| hex(&c.head().source)).filter(|s| s.contains(|c| c != '0')),
    }))
}

fn make_image(job: &Job, serve: bool) -> Result<Value, Fail> {
    job.only(&["source", "target", "mode", "check", "skip_bad", "base", "base_kind"])?;
    let start = Instant::now();
    let t = object(job.args.get("target"), "target", &["path", "format", "kind", "password", "level", "part_size"])?;
    let path = absolute(text(t, "path")?)?;
    let format = match text(t, "format")? {
        Some(f) => super::format_name(f)?,
        None => {
            let ending = path.extension().and_then(|e| e.to_str()).unwrap_or("").to_ascii_lowercase();
            match ending.as_str() {
                "cqimg" => "cqimg",
                "img" | "dd" | "raw" => "raw",
                "vhd" => "vhd",
                "vhdx" => "vhdx",
                _ => return Err(Fail::protocol("The target has no format.")),
            }
        }
    };
    let fixed = match text(t, "kind")? {
        None | Some("dynamic") => false,
        Some("fixed") => true,
        Some(_) => return Err(Fail::protocol("kind is \"fixed\" or \"dynamic\".")),
    };
    let password = password(t)?;
    let level = number(t, "level", 3)?;
    let part_size = number(t, "part_size", 0)?;
    if level > 19 || (part_size > 0 && part_size < cqimg::LEAST_PART) {
        return Err(Fail::protocol("The level or the size of a part is out of range."));
    }
    if format != "cqimg" && (password.is_some() || part_size > 0) {
        return Err(Fail::protocol("Only a Conqueror image can have a password or parts."));
    }
    let by_use = match job.args.get("mode").and_then(Value::as_str).unwrap_or("used") {
        "used" => true,
        "all" => false,
        _ => return Err(Fail::protocol("mode is \"used\" or \"all\".")),
    };
    let full = match text(&job.args, "base_kind")? {
        None | Some("last") => false,
        Some("full") => true,
        Some(_) => return Err(Fail::protocol("base_kind is \"last\" or \"full\".")),
    };
    let base = text(&job.args, "base")?.map(|b| absolute(Some(b))).transpose()?;
    if base.is_some() && format != "cqimg" {
        return Err(Fail::protocol("Only a Conqueror image can be incremental."));
    }
    let secret = password.as_ref().map(|p| p.as_str());
    // a prune looks only at files with this ending, and it must see each image that needs another one
    if base.is_some() && path.extension().is_none_or(|e| !e.eq_ignore_ascii_case("cqimg")) {
        return Err(Fail::protocol("The name of an incremental image must end with .cqimg."));
    }
    let base = base.map(|b| chain::base(job, &b, full, &path, secret)).transpose()?;
    let check = flag(&job.args, "check", true)?;
    let skip_bad = flag(&job.args, "skip_bad", false)?;
    let mut o = open_source(job, serve, path.parent())?;
    o.source.unused = make::unused_ranges(job, &o.source.dev, o.only.as_deref(), &o.settled, by_use)?;
    let mut meta = if format == "cqimg" { facts(job, &o)? } else { Value::Null };
    if let Some(b) = &base {
        b.fits(job, &*o.source.dev, &meta["disk"])?;
        meta["base"] = json!({"kind": if full { "full" } else { "last" }, "uuid": hex(&b.parent.uuid), "file": b.parent.name});
    }
    let target = Target { path: &path, format, fixed, password: secret, level: level as i32, part_size, base: base.as_ref() };
    let made = make::make(job, &o.source, &target, &meta, check, skip_bad, &|| job.control.paused.load(Ordering::Relaxed))?;
    for (offset, length) in made.bad.iter().take(10_000) {
        job.row(json!({"offset": offset, "length": length}));
    }
    Ok(json!({
        "written": true, "size": made.size, "file_size": made.file_size, "parts": made.parts, "checked": made.checked,
        "bad": made.bad.len(), "seconds": start.elapsed().as_secs_f64(), "hash": made.hash, "live": o.locks.live,
        "uuid": made.uuid.map(|u| hex(&u)), "parent": base.map(|b| b.parent.name), "unchanged": made.same,
    }))
}

fn join(job: &Job) -> Result<Value, Fail> {
    job.only(&["image", "from", "target"])?;
    let s = spec(job.args.get("image"), "image")?;
    let from = text(&job.args, "from")?.map(|f| absolute(Some(f))).transpose()?;
    let t = object(job.args.get("target"), "target", &["path", "part_size"])?;
    let part_size = number(t, "part_size", 0)?;
    if part_size > 0 && part_size < cqimg::LEAST_PART {
        return Err(Fail::protocol("The size of a part is out of range."));
    }
    let target = absolute(text(t, "path")?)?;
    chain::join(job, &s.path, from.as_deref(), &target, s.password.as_ref().map(|p| p.as_str()), part_size, &|| job.control.paused.load(Ordering::Relaxed))
}

/// The rules, and the plan of them or its run.
fn prune_images(job: &Job, run: bool) -> Result<Value, Fail> {
    let known: &[&str] = &["folder", "keep", "verified", "one_source", "joins", "utc_offset", "plan", "password"];
    job.only(if run { known } else { &known[..6] })?;
    let folder = absolute(text(&job.args, "folder")?)?;
    let none = Map::new();
    let k = match job.args.get("keep") {
        None | Some(Value::Null) => &none,
        v => object(v, "keep", &["last", "days", "weeks", "months", "max_bytes"])?,
    };
    let offset = match job.args.get("utc_offset") {
        None | Some(Value::Null) => 0,
        Some(v) => v.as_i64().filter(|n| n.abs() <= 1440).ok_or_else(|| Fail::protocol("utc_offset is not a number of minutes."))?,
    };
    let keep = prune::Keep {
        last: number(k, "last", 0)?,
        days: number(k, "days", 0)?,
        weeks: number(k, "weeks", 0)?,
        months: number(k, "months", 0)?,
        max_bytes: number(k, "max_bytes", 0)?,
        offset,
        joins: flag(&job.args, "joins", true)?,
        now: std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as i64),
        own: flag(&job.args, "one_source", false)?,
    };
    let latest = job.args.get("verified").and_then(|v| v.get(0)).and_then(Value::as_str).map(str::to_ascii_lowercase);
    let verified = match job.args.get("verified") {
        None | Some(Value::Null) => Default::default(),
        Some(v) => v.as_array().and_then(|a| a.iter().map(|v| v.as_str().map(str::to_ascii_lowercase)).collect()).ok_or_else(|| Fail::protocol("verified is not a list of UUIDs."))?,
    };
    let r = prune::Request { folder: &folder, keep, verified, latest, one_source: flag(&job.args, "one_source", false)? };
    if !run {
        return prune::plan(job, &r);
    }
    let secret = password(&job.args)?;
    prune::run(job, &r, job.text("plan")?, secret.as_ref().map(|p| p.as_str()), &|| job.control.paused.load(Ordering::Relaxed))
}

fn run_diff(job: &Job) -> Result<Value, Fail> {
    job.only(&["old", "new", "part", "most"])?;
    let open = |k: &str| -> Result<Shared, Fail> { Ok(super::open(&spec(job.args.get(k), k)?, false)?.into()) };
    let (old, new) = (open("old")?, open("new")?);
    let part = match job.args.get("part") {
        None | Some(Value::Null) => None,
        Some(v) => Some(v.as_u64().ok_or_else(|| Fail::protocol("part is not a whole number."))?),
    };
    diff::diff(job, old, new, part, job.num("most", 100_000)?)
}

fn run_protect(job: &Job) -> Result<Value, Fail> {
    job.only(&["path", "on"])?;
    let path = absolute(text(&job.args, "path")?)?;
    if !path.is_file() {
        return Err(Fail::new("gone", "This image isn't there."));
    }
    let files = match job.args.get("on") {
        None | Some(Value::Null) => 0,
        Some(v) => protect::set(&path, v.as_bool().ok_or_else(|| Fail::protocol("on is not true or false."))?)?,
    };
    Ok(json!({"protected": protect::is_on(&path), "files": files}))
}

fn compare(job: &Job, serve: bool) -> Result<Value, Fail> {
    job.only(&["image", "source"])?;
    let (_, image) = image(job)?;
    let o = open_source(job, serve, None)?;
    let mut done = verify::compare(job, image, &o.source)?;
    done["live"] = json!(o.locks.live);
    Ok(done)
}

fn run_verify(job: &Job) -> Result<Value, Fail> {
    job.only(&["image"])?;
    verify::verify(job, &spec(job.args.get("image"), "image")?)
}

fn list(job: &Job) -> Result<Value, Fail> {
    job.only(&["image", "part", "folder", "from", "count"])?;
    let (spec, image) = image(job)?;
    let v = browse::open(job, &spec, image, job.num("part", 0)?)?;
    let folder = job.args.get("folder").and_then(Value::as_str).unwrap_or("");
    browse::list(job, &v, folder, job.num("from", 0)?, job.num("count", 1000)?)
}

fn extract(job: &Job) -> Result<Value, Fail> {
    job.only(&["image", "part", "items", "folder", "conflict"])?;
    let (items, folder, keep_both) = extract_args(job)?;
    let (spec, image) = image(job)?;
    let v = browse::open(job, &spec, image, job.num("part", 0)?)?;
    browse::extract(job, &v, &items, &folder, keep_both)
}

/// The members `items`, `folder` and `conflict` of a copy.
fn extract_args(job: &Job) -> Result<(Vec<String>, PathBuf, bool), Fail> {
    let items: Option<Vec<String>> = job.args.get("items").and_then(Value::as_array).and_then(|a| a.iter().map(|v| v.as_str().map(str::to_string)).collect());
    let items = items.filter(|i| !i.is_empty()).ok_or_else(|| Fail::protocol("items is not a list of paths."))?;
    let folder = absolute(job.args.get("folder").and_then(Value::as_str))?;
    let keep_both = match job.args.get("conflict").and_then(Value::as_str).unwrap_or("skip") {
        "skip" => false,
        "keep_both" => true,
        _ => return Err(Fail::protocol("conflict is \"skip\" or \"keep_both\".")),
    };
    Ok((items, folder, keep_both))
}

/// The file system of the partition of a request on a disk.
fn disk_volume(job: &Job, fresh: bool) -> Result<browse::Volume, Fail> {
    let (dev, part) = job.open_part()?;
    let d = job.disk()?;
    let key = d.image.as_ref().map_or_else(|| format!("{}|{}|{}|{}", d.number, d.path, d.serial, d.size), |i| i.0.clone());
    browse::open_part(job, dev, key, part.start, fresh)
}

/// `fs_list`: one folder of a partition of a disk. The first page of the top folder reads the file system again.
pub fn fs_list(job: &Job) -> Result<Value, Fail> {
    job.only(&["folder", "from", "count"])?;
    let folder = job.args.get("folder").and_then(Value::as_str).unwrap_or("");
    let from = job.num("from", 0)?;
    let v = disk_volume(job, from == 0 && folder.trim_matches('/').is_empty())?;
    browse::list(job, &v, folder, from, job.num("count", 1000)?)
}

/// `fs_read`: the content of one file of a partition, for a drive that is open in a tab. It writes nothing.
pub fn fs_read(job: &Job) -> Result<Value, Fail> {
    job.only(&["path", "offset", "length"])?;
    let path = job.text("path")?;
    browse::read(job, &disk_volume(job, false)?, path, job.num("offset", 0)?, job.num("length", 0)?)
}

/// `fs_extract`: copies files of a partition of a disk into a folder of another disk.
pub fn fs_extract(job: &Job) -> Result<Value, Fail> {
    job.only(&["items", "folder", "conflict"])?;
    let (items, folder, keep_both) = extract_args(job)?;
    let folder = std::fs::canonicalize(folder).map_err(|_| Fail::protocol("The target folder isn't there."))?;
    let d = job.disk()?;
    if d.image.is_none() {
        crate::rescue::target::refuse_same_disk(&folder, d).map_err(|e| {
            if e.text.starts_with("The image") {
                Fail::new(e.code, "The files would be on the disk that Conqueror copies them from. Choose a folder on another disk.")
            } else {
                e
            }
        })?;
    }
    // the places of the content must be the ones of now
    let v = disk_volume(job, true)?;
    browse::extract(job, &v, &items, &folder, keep_both)
}

fn vdisk_new(job: &Job) -> Result<Value, Fail> {
    job.only(&["path", "format", "kind", "size"])?;
    let path = absolute(Some(job.text("path")?))?;
    let fixed = match job.text("kind")? {
        "fixed" => true,
        "dynamic" => false,
        _ => return Err(Fail::protocol("kind is \"fixed\" or \"dynamic\".")),
    };
    vdisk::new_disk(&path, super::format_name(job.text("format")?)?, fixed, job.num("size", 0)?)
}

fn vdisk_resize(job: &Job) -> Result<Value, Fail> {
    job.only(&["image", "size"])?;
    vdisk::resize(&spec(job.args.get("image"), "image")?, job.num("size", 0)?)
}

fn vdisk_compact(job: &Job) -> Result<Value, Fail> {
    job.only(&["image", "target", "check"])?;
    let target = absolute(Some(job.text("target")?))?;
    vdisk::compact(job, &spec(job.args.get("image"), "image")?, &target, flag(&job.args, "check", true)?)
}

fn iso_make(job: &Job) -> Result<Value, Fail> {
    job.only(&["folder", "path", "label"])?;
    let folder = absolute(Some(job.text("folder")?))?;
    let path = absolute(Some(job.text("path")?))?;
    let label = job.args.get("label").and_then(Value::as_str).unwrap_or("");
    let mut told = |p: &Path, text: &str| job.row(json!({"path": browse::short(&p.to_string_lossy()), "text": text}));
    let parent = path.parent().ok_or_else(|| Fail::protocol("The target has no folder."))?;
    // the image cannot be a part of its own content
    if let (Ok(a), Ok(b)) = (std::fs::canonicalize(parent), std::fs::canonicalize(&folder)) {
        if a.starts_with(&b) {
            return Err(Fail::protocol("Save the image outside the folder that goes on the disc."));
        }
    }
    let plan = iso::Plan::new(&folder, label, &mut told, &|| job.alive())?;
    let (free, fat32) = super::out::space(parent)?;
    if plan.size() > free {
        return Err(Fail::new("no_space", "There isn't enough free space for the image."));
    }
    if fat32 && plan.size() > u64::from(u32::MAX) {
        return Err(Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
    }
    let summary = plan.summary();
    let mut out = super::out::Outputs::default();
    let mut file = out.create(&path)?;
    plan.write(&mut file, &mut told, &mut |done| {
        job.progress("write", done, summary.bytes, 0);
        job.alive()
    })?;
    file.sync_all()?;
    drop(file);
    let file_size = out.bytes();
    out.commit()?;
    Ok(json!({"files": summary.files, "bytes": summary.bytes, "file_size": file_size}))
}

fn iso_read(job: &Job) -> Result<Value, Fail> {
    job.only(&["drive", "path", "check"])?;
    let start = Instant::now();
    let drive = job.text("drive")?;
    let path = absolute(Some(job.text("path")?))?;
    let letter = drive.len() == 2 && drive.ends_with(':') && drive.starts_with(|c: char| c.is_ascii_alphabetic());
    let name = if cfg!(windows) && letter {
        format!(r"\\.\{drive}")
    } else if cfg!(unix) && drive.strip_prefix("/dev/").is_some_and(|n| !n.contains(['/', '.'])) {
        drive.to_string()
    } else if !sys::elevated() && Path::new(drive).is_file() {
        // a file in the place of a drive, for tests
        drive.to_string()
    } else {
        return Err(Fail::protocol("The drive is not valid."));
    };
    let raw = source::open_volume(&name, 2048)?;
    let size = iso::volume_size(&*raw)?;
    if size == 0 || size > raw.size() {
        return Err(Fail::new("damaged", "The disc says a size that it doesn't have."));
    }
    let dev: Arc<dyn crate::dev::Dev> = Arc::new(crate::dev::Window::new(raw, 0, size));
    let source = Source { dev, image: None, unused: Vec::new() };
    let target = Target { path: &path, format: "raw", fixed: true, password: None, level: 0, part_size: 0, base: None };
    let made = make::make(job, &source, &target, &Value::Null, flag(&job.args, "check", true)?, true, &|| job.control.paused.load(Ordering::Relaxed))?;
    for (offset, length) in made.bad.iter().take(10_000) {
        job.row(json!({"offset": offset, "length": length}));
    }
    Ok(json!({
        "written": true, "size": made.size, "file_size": made.file_size, "parts": 1, "checked": made.checked,
        "bad": made.bad.len(), "seconds": start.elapsed().as_secs_f64(), "hash": made.hash,
    }))
}
