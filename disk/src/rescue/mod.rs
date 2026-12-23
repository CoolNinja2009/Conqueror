//! `rescue`: a damaged disk or partition goes into a raw image file, with a map of what is read (docs/notes/disks-rescue-protocol.md).
//! The source is only read. The image is on another disk, and `ConquerorDiskWrite` puts it back on a disk later.
pub mod engine;
pub mod map;
pub mod plan;
pub mod saved;
pub mod target;

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, RecvTimeoutError};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde_json::{json, Map as Members, Value};

use self::engine::{Core, End, Options, Phases, Say, Temperature, Timing};
use self::map::{Map, Place, BAD, DONE, UNSCRAPED, UNTRIED, UNTRIMMED};
use self::plan::Want;
use crate::dev::{Dev, FileDev};
use crate::image::out::space;
use crate::job::{DiskRef, Fail, Job};

const ARGS: &[&str] = &[
    "target", "image", "import", "block", "phases", "reverse", "retries", "max_errors", "min_rate", "max_rate", "timeout_s", "max_temp", "slow_ms", "rest_s", "cells",
    "first", "only_used", "files",
];

/// What the rescue reads.
pub struct Source {
    pub dev: Arc<dyn Dev>,
    /// What the record tells about the source. A later run must tell the same.
    pub identity: Value,
    /// The source is one partition.
    pub partition: bool,
    /// The disk of the system that the image must not be on.
    pub disk: Option<DiskRef>,
    /// The file that is the source.
    pub file: Option<PathBuf>,
    pub temperature: Option<Temperature>,
}

fn flag(job: &Job, key: &str) -> Result<bool, Fail> {
    match job.args.get(key) {
        None | Some(Value::Null) => Ok(false),
        Some(v) => v.as_bool().ok_or_else(|| Fail::protocol(format!("{key} is not true or false."))),
    }
}

fn limited(job: &Job, key: &str, default: u64, most: u64) -> Result<u64, Fail> {
    let v = job.num(key, default)?;
    if v <= most {
        Ok(v)
    } else {
        Err(Fail::protocol(format!("{key} is more than {most}.")))
    }
}

fn options(job: &Job, sector: u64) -> Result<(Options, Want), Fail> {
    let d = Options::default();
    let block = limited(job, "block", d.block.max(sector), engine::MOST_BLOCK)?;
    if block == 0 || block % sector != 0 {
        return Err(Fail::protocol("The block size is not a number of whole sectors."));
    }
    let phases = match job.args.get("phases").filter(|v| !v.is_null()).map(Value::as_str) {
        None => d.phases,
        Some(Some("quick")) => Phases::Quick,
        Some(Some("copy")) => Phases::Copy,
        Some(Some("trim")) => Phases::Trim,
        Some(Some("scrape")) => Phases::Scrape,
        Some(Some("all")) => Phases::All,
        _ => return Err(Fail::protocol("phases is not valid.")),
    };
    let options = Options {
        block,
        phases,
        reverse: flag(job, "reverse")?,
        retries: limited(job, "retries", u64::from(d.retries), 1000)? as u32,
        max_errors: match job.args.get("max_errors") {
            None | Some(Value::Null) => None,
            Some(_) => Some(job.num("max_errors", 0)?),
        },
        min_rate: job.num("min_rate", 0)?,
        max_rate: job.num("max_rate", 0)?,
        timeout_s: limited(job, "timeout_s", 0, 1 << 30)?,
        max_temp: limited(job, "max_temp", 0, 100)?,
        slow_ms: limited(job, "slow_ms", 0, 3_600_000)?,
        rest_s: limited(job, "rest_s", d.rest_s, 3600)?,
        cells: limited(job, "cells", 0, 4096)?,
    };
    let used = match job.args.get("first").filter(|v| !v.is_null()).map(Value::as_str) {
        None => false,
        Some(Some("used")) => true,
        _ => return Err(Fail::protocol("first is not valid.")),
    };
    let files = match job.args.get("files") {
        None | Some(Value::Null) => Vec::new(),
        Some(v) => {
            let list = v.as_array().filter(|a| a.len() <= 1000);
            let list = list.and_then(|a| a.iter().map(|f| f.as_str().filter(|f| !f.is_empty() && !f.contains('\0'))).collect::<Option<Vec<_>>>());
            let list = list.ok_or_else(|| Fail::protocol("files is not a list of paths."))?;
            list.iter().map(|f| format!("/{}", f.replace('\\', "/").trim_start_matches('/'))).collect()
        }
    };
    Ok((options, Want { used, only_used: flag(job, "only_used")?, files }))
}

/// The temperature from the disk itself. The command runs on its own thread, so a disk that hangs cannot stop the rescue.
fn temperature(d: DiskRef) -> Temperature {
    let (ask, asked) = channel::<()>();
    let (tell, answer) = channel::<Option<u64>>();
    std::thread::spawn(move || {
        for () in asked {
            let t = crate::smart::open(&d).and_then(|disk| disk.health()).ok().and_then(|h| h.0.celsius);
            if tell.send(t).is_err() {
                break;
            }
        }
    });
    let mut waiting = false;
    Box::new(move || {
        if !waiting {
            ask.send(()).ok()?;
        }
        let got = answer.recv_timeout(Duration::from_secs(10));
        waiting = matches!(got, Err(RecvTimeoutError::Timeout));
        got.ok().flatten()
    })
}

/// The source of the request: the disk, its partition, or an image file.
fn source(job: &Job) -> Result<Source, Fail> {
    if let Some(image) = job.args.get("image").filter(|v| !v.is_null()) {
        let wrong = || Fail::protocol("The image of the request is not valid.");
        if job.disk.is_some() || job.part.is_some() {
            return Err(Fail::protocol("The request has a disk and an image."));
        }
        let o = image.as_object().filter(|o| o.keys().all(|k| k == "path" || k == "sector")).ok_or_else(wrong)?;
        let path = o.get("path").and_then(Value::as_str).filter(|p| Path::new(p).is_absolute()).ok_or_else(wrong)?;
        let sector = o.get("sector").map_or(Some(512), Value::as_u64).filter(|s| [512, 1024, 2048, 4096].contains(s)).ok_or_else(wrong)?;
        if !fs::metadata(path)?.is_file() {
            return Err(wrong());
        }
        let dev = Arc::new(FileDev::open(path, sector as u32)?);
        return Ok(Source { dev, identity: json!({"image": true}), partition: false, disk: None, file: Some(path.into()), temperature: None });
    }
    let d = job.disk()?.clone();
    let (dev, part) = match job.part {
        Some(_) => job.open_part().map(|(dev, p)| (dev, Some(p)))?,
        None => (job.open()?, None),
    };
    if let Some(p) = part {
        if p.start % u64::from(dev.sector().max(1)) != 0 {
            return Err(Fail::protocol("The partition does not start at a sector."));
        }
    }
    let identity = json!({"model": d.model, "serial": d.serial, "part": part.map(|p| json!({"start": p.start, "length": p.length}))});
    let file = d.image.as_ref().map(|i| PathBuf::from(&i.0));
    let real = d.image.is_none();
    Ok(Source {
        dev,
        identity,
        partition: part.is_some(),
        temperature: (real && job.args.contains_key("max_temp")).then(|| temperature(d.clone())),
        disk: real.then_some(d),
        file,
    })
}

struct Opened {
    image: fs::File,
    map: Map,
    place: Place,
    /// The file system can have holes in the image.
    holes: bool,
}

/// The image and its map: new, or those of an earlier run.
fn open_target(path: &Path, size: u64, sector: u64, identity: &Value, import: bool, only_used: bool) -> Result<Opened, Fail> {
    let map_path = target::map_path(path);
    let (has_image, has_map, record) = (path.symlink_metadata().is_ok(), map_path.symlink_metadata().is_ok(), target::read_record(path)?);
    let folder = path.parent().ok_or_else(|| Fail::protocol("The target has no folder."))?;
    let new_record = json!({"v": 1, "size": size, "sector": sector, "source": identity, "marked": false});
    if !has_image && !has_map && record.is_none() {
        let (free, fat32) = space(folder)?;
        // with only the used areas, the need is known after the file systems are read
        target::room(size, if only_used { 0 } else { size }, free, fat32)?;
        let image = target::open_image(path, true)?;
        let holes = target::sparse(&image);
        let made = image.set_len(size).map_err(Fail::from).and_then(|()| target::save_record(path, &new_record)).and_then(|()| {
            target::save(&map_path, &Map::new(size).text(Place::default()))
        });
        if let Err(e) = made {
            drop(image);
            for f in [path.to_path_buf(), target::record_path(path), map_path] {
                let _ = fs::remove_file(f);
            }
            return Err(e);
        }
        return Ok(Opened { image, map: Map::new(size), place: Place::default(), holes });
    }
    if !has_image {
        return Err(Fail::new("damaged", "The image of this map is not there."));
    }
    if !has_map {
        return Err(Fail::new("exists", "A file with this name is there already, and it has no map."));
    }
    let image = target::open_image(path, false)?;
    let text = target::read_text(&map_path)?;
    let damaged = |e: String| Fail::new("damaged", format!("The map is damaged: {e}."));
    let known = record.as_ref().filter(|r| !r["source"].is_null());
    let (map, place) = match known {
        Some(r) => {
            if r["size"].as_u64() != Some(size) || r["sector"].as_u64() != Some(sector) || r["source"] != *identity {
                return Err(Fail::new("identity", "This map is for another source."));
            }
            Map::read(&text, Some(size), sector).map_err(damaged)?
        }
        None => {
            if !import {
                return Err(Fail::new("identity", "The map has no record of its source. Import it to go on."));
            }
            let (map, place) = Map::read(&text, None, sector).map_err(damaged)?;
            if map.size() != size {
                return Err(Fail::new("identity", "The map is for a source of another size."));
            }
            (map, place)
        }
    };
    target::check_length(&map, image.metadata()?.len())?;
    let holes = target::sparse(&image);
    if image.metadata()?.len() < size {
        image.set_len(size)?;
    }
    if record.as_ref().is_some_and(|r| r["marked"].as_bool() == Some(true)) {
        saved::unmark(&image, &map, sector, &mut |_| Ok(()))?;
    }
    target::save_record(path, &new_record)?;
    Ok(Opened { image, map, place, holes })
}

fn totals(map: &Map) -> Members<String, Value> {
    let v = json!({"size": map.size(), "rescued": map.bytes(DONE), "bad": map.bytes(BAD), "failed": map.bytes(UNTRIMMED) + map.bytes(UNSCRAPED), "untried": map.bytes(UNTRIED)});
    match v {
        Value::Object(o) => o,
        _ => Members::new(),
    }
}

/// The rescue of an open source into the image of the request.
pub fn run_on(job: &Job, mut source: Source, times: Timing) -> Result<Value, Fail> {
    job.only(ARGS)?;
    let size = source.dev.size();
    let sector = u64::from(source.dev.sector().max(1));
    if size == 0 {
        return Err(Fail::unsupported("The source is empty."));
    }
    let (options, want) = options(job, sector)?;
    let path = target::image_path(job.text("target")?)?;
    let folder = path.parent().ok_or_else(|| Fail::protocol("The target has no folder."))?.to_path_buf();
    if let Some(d) = &source.disk {
        target::refuse_same_disk(&folder, d)?;
    }
    if let Some(file) = &source.file {
        for f in [path.clone(), target::map_path(&path), target::record_path(&path)] {
            if target::same_file(&f, file)? {
                return Err(Fail::new("same_disk", "The image can't be the file that Conqueror rescues."));
            }
        }
    }
    let opened = open_target(&path, size, sector, &source.identity, flag(job, "import")?, want.only_used)?;
    let start = Instant::now();
    let phases = options.phases;
    let say = Say::new(job, job.out());
    let resume = opened.place;
    let core = Arc::new(Mutex::new(Core::new(
        say,
        options,
        times,
        source.dev.clone(),
        opened.image,
        target::map_path(&path),
        opened.map,
        resume,
        source.temperature.take(),
    )));
    let planned = plan::tiers(&core, &want, source.partition);
    let mut core = core.lock().unwrap_or_else(|p| p.into_inner());
    let core = &mut *core;
    let result = planned.and_then(|tiers| {
        core.domain = crate::map::merge(tiers.concat());
        // what the image still needs must be free
        if opened.holes {
            let need = core.domain.iter().map(|r| r.1 - r.0).sum::<u64>() - core.map.count(DONE, &core.domain);
            let (free, fat32) = space(&folder)?;
            target::room(size, need, free, fat32)?;
        }
        core.run(&tiers, resume)
    });
    let saved = core.finish();
    let ended = match result {
        Ok(()) => {
            if phases == Phases::All {
                "complete"
            } else {
                "phases"
            }
        }
        Err(End::Stopped) => {
            return match saved {
                Err(End::Failed(e)) => Err(e),
                _ => Err(Fail::stopped()),
            }
        }
        Err(End::Timeout) => "timeout",
        Err(End::Gone) => "gone",
        Err(End::MaxErrors) => "max_errors",
        Err(End::Failed(e)) => return Err(e),
    };
    if let Err(End::Failed(e)) = saved {
        return Err(e);
    }
    let mut done = totals(&core.map);
    let asked: u64 = core.domain.iter().map(|r| r.1 - r.0).sum();
    done.insert("ended".into(), json!(ended));
    done.insert("asked".into(), json!(asked));
    done.insert("left".into(), json!(asked - core.map.count(DONE, &core.domain)));
    done.insert("errors".into(), json!(core.errors));
    done.insert("seconds".into(), json!(start.elapsed().as_secs()));
    done.insert("target".into(), json!(path.to_string_lossy()));
    done.insert("map".into(), json!(target::map_path(&path).to_string_lossy()));
    Ok(Value::Object(done))
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(ARGS)?;
    let source = source(job)?;
    run_on(job, source, Timing::default())
}
