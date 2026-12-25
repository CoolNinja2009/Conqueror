//! Files by their type, for a file system that is gone. The search looks at the start of each sector for the mark of a type, and the structure
//! of the format gives the end. With a map of the free space, it reads only that.
use std::sync::Arc;

use super::files::{Item, Tick};
use super::formats::{Src, Type, TYPES};
use super::{volume, State};
use crate::dev::{read_bytes, Dev};
use crate::fs::{Entry, Extent, Runs};
use crate::job::Fail;

const BLOCK: u64 = 4 << 20;

fn item(end: &str, at: u64, len: u64, sector: u64) -> Item {
    Item {
        id: format!("c{end}.{at:x}.{len:x}"),
        folder: String::new(),
        name: format!("{:010}.{end}", at / sector),
        state: State::Complete,
        why: "",
        lost: true,
        entry: Entry { size: len, valid: len, extents: vec![Extent { file_offset: 0, offset: Some(at), length: len, unwritten: false }], ..Default::default() },
    }
}

/// The free space of the file system, as (start, end) in the partition. None: there is no map, so all of the partition counts.
fn free(dev: &Arc<dyn Dev>, tick: &mut Tick) -> Result<Option<Vec<(u64, u64)>>, Fail> {
    let Ok((fs, _)) = volume::open(dev.clone()) else { return Ok(None) };
    let l = fs.layout();
    let mut list = Vec::new();
    let mut next = 0;
    let mut n = 0u32;
    let mut used = |at: u64, count: u64| {
        n += 1;
        if n % 4096 == 0 {
            tick("map", at, l.clusters)?;
        }
        if at > next {
            list.push((l.first + next * l.cluster_size, l.first + at * l.cluster_size));
        }
        next = at + count;
        Ok(())
    };
    let mut runs = Runs::default();
    let read = fs.used(&mut |at, count| runs.add(at, count, &mut used)).and_then(|()| runs.end(&mut used));
    match read {
        Err(e) if e.code == "stopped" => return Err(e),
        Err(_) => return Ok(None),
        Ok(()) => {}
    }
    if next < l.clusters {
        list.push((l.first + next * l.cluster_size, l.end()));
    }
    list.retain(|r| r.0 < r.1 && r.1 <= dev.size());
    Ok(Some(list))
}

/// Searches a partition. True: its free space has almost only zeros, so the disk probably cleared the deleted data.
pub fn find(dev: &Arc<dyn Dev>, types: &[&'static Type], tick: &mut Tick, give: &mut dyn FnMut(Item)) -> Result<bool, Fail> {
    let map = free(dev, tick)?;
    let known = map.is_some();
    let areas = map.unwrap_or_else(|| vec![(0, dev.size())]);
    let total: u64 = areas.iter().map(|a| a.1 - a.0).sum();
    let sector = u64::from(dev.sector().max(512));
    let (mut done, mut sectors, mut zeros) = (0u64, 0u64, 0u64);
    for (from, end) in areas {
        let mut at = from;
        while at < end {
            tick("types", done + (at - from), total)?;
            let len = (end - at).min(BLOCK);
            let data = match read_bytes(&**dev, at, len as usize) {
                Ok(d) => d,
                Err(_) => {
                    // a bad sector: read this block in small pieces, and leave out what the disk can't read
                    let mut d = vec![0; len as usize];
                    for (i, piece) in d.chunks_mut(64 << 10).enumerate() {
                        let place = at + i as u64 * (64 << 10);
                        tick("types", done + (place - from), total)?;
                        match read_bytes(&**dev, place, piece.len()) {
                            Ok(b) => piece.copy_from_slice(&b),
                            Err(_) => {
                                for (j, one) in piece.chunks_mut(sector as usize).enumerate() {
                                    if let Ok(b) = read_bytes(&**dev, place + j as u64 * sector, one.len()) {
                                        one.copy_from_slice(&b);
                                    }
                                }
                            }
                        }
                    }
                    d
                }
            };
            let mut next = at + len;
            let mut i = 0;
            while i < len {
                let b = &data[i as usize..(i + sector).min(len) as usize];
                sectors += 1;
                if crate::image::is_zero(b) {
                    zeros += 1;
                    i += sector;
                    continue;
                }
                let start = at + i;
                let mut found = None;
                for t in types.iter().filter(|t| (t.mark)(b)) {
                    let stopped = std::cell::Cell::new(None);
                    let checked = std::cell::RefCell::new(&mut *tick);
                    // a long file must not hide a stop
                    let stop = || {
                        let r = (checked.borrow_mut())("types", done + (start - from), total);
                        let bad = r.is_err();
                        if let Err(e) = r {
                            stopped.set(Some(e));
                        }
                        bad
                    };
                    let size = (t.measure)(&mut Src::new(&**dev, start, end - start, &stop));
                    if let Some(e) = stopped.take() {
                        return Err(e);
                    }
                    if let Some((n, name)) = size.filter(|s| s.0 > 0 && s.0 <= end - start) {
                        found = Some((n, name));
                        break;
                    }
                }
                let Some((n, name)) = found else {
                    i += sector;
                    continue;
                };
                give(item(name, start, n, sector));
                i += n.next_multiple_of(sector);
                if i >= len {
                    next = (at + i).min(end);
                }
            }
            at = next.max(at + len);
        }
        done += end - from;
    }
    tick("types", total, total)?;
    Ok(known && sectors >= 2048 && zeros * 20 >= sectors * 19)
}

/// The file with this id. The mark must still be there.
pub fn by_id(dev: &Arc<dyn Dev>, id: &str) -> Option<Item> {
    let mut p = id.strip_prefix('c')?.split('.');
    let (end, at, len) = (p.next()?, u64::from_str_radix(p.next()?, 16).ok()?, u64::from_str_radix(p.next()?, 16).ok()?);
    let sector = u64::from(dev.sector().max(512));
    if p.next().is_some() || len == 0 || !at.is_multiple_of(sector) || at.checked_add(len).is_none_or(|e| e > dev.size()) || end.len() > 6 || !end.bytes().all(|c| c.is_ascii_alphanumeric()) {
        return None;
    }
    let head = read_bytes(&**dev, at, sector.min(len) as usize).ok()?;
    TYPES.iter().any(|t| (t.mark)(&head)).then(|| item(end, at, len, sector))
}
