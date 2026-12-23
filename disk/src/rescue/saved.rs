//! The operations on an image that is there: `rescue_info`, `rescue_mark` and `rescue_report`. They do not use the source.
use std::fs::File;
use std::io;
use std::sync::Arc;

use serde_json::{json, Value};

use super::map::{Map, Ranges, DONE, UNTRIED};
use super::target::{self, Saved};
use super::totals;
use crate::dev::{read_exact_at, Dev, Window};
use crate::fs::{self, Walk};
use crate::image::{is_zero, out::space, write_at};
use crate::job::{Fail, Job};
use crate::map::shown;
use crate::table;

/// The text that fills a sector that is not read, so that a later look at a file shows where the holes are.
pub const MARK: &[u8] = b"CONQUEROR:UNREAD-SECTOR ";
const MOST_ROWS: usize = 20_000;
const CHUNK: u64 = 1 << 20;

/// Called with the bytes that are done. An error stops the work.
type Tick<'a> = dyn FnMut(u64) -> Result<(), Fail> + 'a;

fn marker(sector: usize) -> Vec<u8> {
    MARK.iter().copied().cycle().take(sector).collect()
}

/// The sectors that are not done, in pieces of at most 1 MiB.
fn pieces<'a>(map: &'a Map, untried: bool) -> impl Iterator<Item = (u64, u64)> + 'a {
    map.areas().filter(move |a| a.2 != DONE && (untried || a.2 != UNTRIED)).flat_map(|(a, b, _)| {
        (0..(b - a).div_ceil(CHUNK)).map(move |i| (a + i * CHUNK, (a + (i + 1) * CHUNK).min(b)))
    })
}

/// Writes the marker into the sectors that are not read. `untried`: also into those that were not tried.
pub fn mark_sectors(image: &File, map: &Map, sector: u64, untried: bool, tick: &mut Tick) -> Result<u64, Fail> {
    let one = marker(sector as usize);
    let mut done = 0;
    for (a, b) in pieces(map, untried) {
        tick(done)?;
        let data: Vec<u8> = one.iter().copied().cycle().take((b - a) as usize).collect();
        write_at(image, a, &data)?;
        done += b - a;
    }
    image.sync_all()?;
    Ok(done)
}

/// Puts zeros back into each sector that has the marker.
pub fn unmark(image: &File, map: &Map, sector: u64, tick: &mut Tick) -> Result<u64, Fail> {
    let one = marker(sector as usize);
    let (mut done, mut cleared) = (0, 0);
    let length = image.metadata()?.len();
    for (a, b) in pieces(map, true) {
        tick(done)?;
        done += b - a;
        let b = b.min(length);
        if a >= b {
            continue;
        }
        let mut data = vec![0; (b - a) as usize];
        read_exact_at(image, a, &mut data)?;
        if is_zero(&data) {
            continue;
        }
        for (i, part) in data.chunks(sector as usize).enumerate() {
            if part == &one[..part.len()] {
                write_at(image, a + i as u64 * sector, &vec![0; part.len()])?;
                cleared += part.len() as u64;
            }
        }
    }
    image.sync_all()?;
    Ok(cleared)
}

fn state_name(status: u8) -> &'static str {
    match status {
        super::map::UNTRIMMED => "trim",
        super::map::UNSCRAPED => "scrape",
        super::map::BAD => "retry",
        DONE => "finished",
        _ => "copy",
    }
}

pub fn info(job: &Job) -> Result<Value, Fail> {
    job.only(&["target", "cells"])?;
    let path = target::image_path(job.text("target")?)?;
    let cells = job.num("cells", 0)?.min(4096);
    let saved = target::load(&path)?;
    if cells > 0 {
        job.row(json!({"area": "map", "cells": saved.map.cells(cells)}));
    }
    let mut done = totals(&saved.map);
    let record = saved.record.unwrap_or(Value::Null);
    done.insert("sector".into(), json!(saved.sector));
    done.insert("phase".into(), json!(state_name(saved.place.status)));
    done.insert("pass".into(), json!(saved.place.pass));
    done.insert("at".into(), json!(saved.place.pos));
    done.insert("source".into(), record["source"].clone());
    done.insert("marked".into(), json!(record["marked"].as_bool() == Some(true)));
    Ok(Value::Object(done))
}

pub fn mark(job: &Job) -> Result<Value, Fail> {
    job.only(&["target", "on", "untried"])?;
    let flag = |k: &str| match job.args.get(k) {
        None | Some(Value::Null) => Ok(None),
        Some(v) => v.as_bool().map(Some).ok_or_else(|| Fail::protocol(format!("{k} is not true or false."))),
    };
    let on = flag("on")?.ok_or_else(|| Fail::protocol("on is missing."))?;
    let untried = flag("untried")?.unwrap_or(false);
    let path = target::image_path(job.text("target")?)?;
    // the open image keeps a rescue of the same image out
    let image = target::open_image(&path, false)?;
    let Saved { map, record, sector, .. } = target::load(&path)?;
    let mut record = record.unwrap_or_else(|| json!({"v": 1, "size": map.size(), "sector": sector}));
    let total: u64 = pieces(&map, !on || untried).map(|p| p.1 - p.0).sum();
    let mut tick = |done: u64| {
        job.progress("mark", done, total, 0);
        job.alive()
    };
    let bytes = if on {
        let holes = target::sparse(&image);
        let folder = path.parent().ok_or_else(|| Fail::protocol("The target has no folder."))?;
        let (free, fat32) = space(folder)?;
        let need = if holes { total } else { map.size().saturating_sub(image.metadata()?.len()) };
        target::room(map.size(), need, free, fat32)?;
        // first the record, so that the next rescue removes the marker also after a stop
        record["marked"] = json!(true);
        target::save_record(&path, &record)?;
        if image.metadata()?.len() < map.size() {
            image.set_len(map.size())?;
        }
        mark_sectors(&image, &map, sector, untried, &mut tick)?
    } else {
        let bytes = unmark(&image, &map, sector, &mut tick)?;
        record["marked"] = json!(false);
        target::save_record(&path, &record)?;
        bytes
    };
    Ok(json!({"bytes": bytes, "marked": on}))
}

/// The image as the source was, with zeros in all that is not read. So a marker is never taken as data.
struct Rescued {
    image: File,
    length: u64,
    map: Map,
    sector: u32,
}
impl Dev for Rescued {
    fn size(&self) -> u64 {
        self.map.size()
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = offset.checked_add(buf.len() as u64).filter(|e| *e <= self.map.size()).ok_or(io::ErrorKind::UnexpectedEof)?;
        buf.fill(0);
        for (a, b, s) in self.map.within(offset, end) {
            let b = b.min(self.length);
            if s == DONE && a < b {
                read_exact_at(&self.image, a, &mut buf[(a - offset) as usize..(b - offset) as usize])?;
            }
        }
        Ok(())
    }
}

/// The bytes of the ranges that are not read, and the first of them.
fn missing(map: &Map, ranges: &[(u64, u64, u64)]) -> (u64, Option<u64>) {
    let (mut bytes, mut first) = (0, None::<u64>);
    for &(on_disk, length, in_file) in ranges {
        for (a, b, s) in map.within(on_disk, on_disk.saturating_add(length)) {
            if s != DONE {
                bytes += b - a;
                let at = in_file + (a - on_disk);
                first = Some(first.map_or(at, |f| f.min(at)));
            }
        }
    }
    (bytes, first)
}

/// The files of the file systems in the image that miss bytes.
pub fn report(job: &Job) -> Result<Value, Fail> {
    job.only(&["target"])?;
    let path = target::image_path(job.text("target")?)?;
    let image = File::open(&path)?;
    let saved = target::load(&path)?;
    let partition = saved.record.as_ref().is_some_and(|r| r["source"]["part"].is_object());
    let size = saved.map.size();
    let unread: u64 = size - saved.map.bytes(DONE);
    let rescued = Arc::new(Rescued { length: image.metadata()?.len(), image, map: saved.map.clone(), sector: saved.sector as u32 });
    let dev: Arc<dyn Dev> = rescued;
    let mut parts: Ranges = vec![(0, size)];
    let mut numbers = vec![0];
    if !partition {
        let t = table::read(&*dev);
        if t.style != table::Style::None {
            let list = t.partitions(&*dev);
            parts = list.iter().map(|p| (p.start, p.length)).collect();
            numbers = list.iter().map(|p| p.n).collect();
        }
    }
    let (mut files, mut lost, mut rows) = (0u64, 0u64, 0usize);
    let mut systems = Vec::new();
    for ((start, length), number) in parts.into_iter().zip(numbers) {
        job.alive()?;
        let system = match fs::open(Arc::new(Window::new(dev.clone(), start, length))) {
            Ok(s) => s,
            Err(e) => {
                job.row(json!({"area": "warning", "code": "file_system", "part": number, "text": e.text}));
                continue;
            }
        };
        systems.push(system.kind().name());
        let walked = system.walk(
            Walk { deleted: false, system: true },
            &mut |done, all| {
                job.progress("files", done, all, 0);
                job.alive()
            },
            &mut |e| {
                job.alive()?;
                let ranges: Vec<(u64, u64, u64)> = e
                    .extents
                    .iter()
                    .filter_map(|x| {
                        let o = x.offset.filter(|o| !x.unwritten && *o < length)?;
                        // the slack after the end of a file has nothing of the file
                        let of_file = if e.folder || e.system { x.length } else { x.length.min(e.size.saturating_sub(x.file_offset)) };
                        Some((start + o, of_file.min(length - o), x.file_offset))
                    })
                    .collect();
                let (bytes, first) = missing(&saved.map, &ranges);
                if bytes == 0 {
                    return Ok(());
                }
                if !e.folder && !e.system {
                    files += 1;
                    lost += bytes;
                }
                if rows < MOST_ROWS {
                    rows += 1;
                    let kind = if e.system { "system" } else if e.folder { "folder" } else { "file" };
                    job.row(json!({"area": "file", "part": number, "kind": kind, "path": shown(&e.path), "size": e.size, "missing": bytes, "at": first}));
                }
                Ok(())
            },
        );
        match walked {
            Err(e) if e.code == "stopped" => return Err(e),
            Err(e) => job.row(json!({"area": "warning", "code": "files", "part": number, "text": e.text})),
            Ok(()) => {}
        }
    }
    Ok(json!({"files": files, "missing": lost, "unread": unread, "fs": systems, "listed": rows}))
}
