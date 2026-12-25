//! `image_verify` and `image_compare`.
use std::sync::Mutex;

use md5::Digest;
use serde_json::{json, Value};

use super::cqimg::{self, BLOCK};
use super::make::{add_range, each_block, Meter, Source};
use super::{hex, Hole, Image, Shared, Spec};
use crate::dev::Dev;
use crate::job::{Fail, Job};

const MOST_FAULTS: usize = 1000;

/// Reads all of the image. A `cqimg` block is compared with its hash; for the other formats, each structure is checked.
pub fn verify(job: &Job, spec: &Spec) -> Result<Value, Fail> {
    let format = match &spec.format {
        Some(f) => super::format_name(f)?,
        None => super::detect(&spec.path)?,
    };
    let cq = (format == "cqimg").then(|| cqimg::CqImage::open(&spec.path, spec.password.as_ref().map(|p| p.as_str()), true)).transpose()?;
    let other = if cq.is_none() { Some(super::open(spec, true)?) } else { None };
    let size = cq.as_ref().map(|c| c.size()).or(other.as_ref().map(|o| o.size())).unwrap_or(0);
    let block = u64::from(BLOCK);
    let count = size.div_ceil(block);
    let faults: Mutex<(u64, Vec<(u64, String)>)> = Mutex::default();
    if let Some((image, md5)) = other.as_ref().and_then(|o| Some((o, o.md5()?))) {
        return with_md5(job, &**image, md5);
    }
    let mut meter = Meter::new(job, "check", size);
    each_block(job, &mut meter, count, |i| {
        let len = (size - i * block).min(block);
        let result = match (&cq, &other) {
            (Some(c), _) => c.load(i).map(drop),
            (None, Some(o)) => {
                if o.hole(i * block, len).is_some() {
                    return Ok(len);
                }
                o.read_at(i * block, &mut vec![0; len as usize])
            }
            _ => Ok(()),
        };
        if let Err(e) = result {
            let mut f = faults.lock().unwrap_or_else(|p| p.into_inner());
            f.0 += 1;
            if f.1.len() < MOST_FAULTS {
                f.1.push((i, e.to_string()));
            }
        }
        Ok(len)
    })?;
    let file = |i: u64| cq.as_ref().filter(|c| c.layer_of(i) > 0).map(|c| c.file_of(i));
    let (bad, mut list) = faults.into_inner().unwrap_or_else(|p| p.into_inner());
    list.sort();
    for (i, text) in list {
        job.row(json!({"block": i, "offset": i * block, "text": text, "file": file(i)}));
    }
    Ok(json!({"result": if bad == 0 { "ok" } else { "damaged" }, "blocks": count, "bad": bad, "uuid": cq.map(|c| hex(&c.head().uuid))}))
}

/// An image with the MD5 of the disk: all of it in one row.
fn with_md5(job: &Job, image: &dyn Image, md5: [u8; 16]) -> Result<Value, Fail> {
    let (size, block) = (image.size(), u64::from(BLOCK));
    let mut meter = Meter::new(job, "check", size);
    let mut sum = md5::Md5::new();
    let mut buf = vec![0; BLOCK as usize];
    let mut bad = 0u64;
    let mut at = 0;
    while at < size {
        job.alive()?;
        let part = &mut buf[..(size - at).min(block) as usize];
        match image.read_at(at, part) {
            Ok(()) => sum.update(&*part),
            Err(e) => {
                bad += 1;
                if bad <= MOST_FAULTS as u64 {
                    job.row(json!({"block": at / block, "offset": at, "text": e.to_string(), "file": null}));
                }
            }
        }
        at += part.len() as u64;
        meter.at(at);
    }
    let same = bad == 0 && sum.finalize()[..] == md5;
    if bad == 0 && !same {
        bad = 1;
        job.row(json!({"block": null, "offset": null, "text": "The MD5 of the disk isn't the one that the image tells.", "file": null}));
    }
    Ok(json!({"result": if same { "ok" } else { "damaged" }, "blocks": size.div_ceil(block), "bad": bad, "uuid": null, "md5": same}))
}

/// The ranges where the image and the source differ. What the image left out as unused does not count.
pub fn compare(job: &Job, image: Shared, source: &Source) -> Result<Value, Fail> {
    let (a, b) = (image.size(), source.dev.size());
    let size = a.min(b);
    let block = u64::from(BLOCK);
    let mut meter = Meter::new(job, "check", size);
    let mut list: Vec<(u64, u64)> = Vec::new();
    let mut different = 0u64;
    let sector = u64::from(image.sector().max(512));
    let mut note = |list: &mut Vec<(u64, u64)>, at: u64, len: u64| {
        different += len;
        let joins = list.last().is_some_and(|l| l.0 + l.1 == at);
        if joins || list.len() < MOST_FAULTS {
            add_range(list, at, len);
        }
    };
    let mut at = 0;
    while at < size {
        job.alive()?;
        let len = (size - at).min(block);
        let hole = image.hole(at, len);
        // a source without data and an image with zeros are the same
        if hole != Some(Hole::Unused) && !(hole == Some(Hole::Zero) && source.hole(at, len) == Some(Hole::Zero)) {
            let mut x = vec![0; len as usize];
            let mut y = crate::dev::Aligned::new(len as usize);
            image.read_at(at, &mut x)?;
            source.dev.read_at(at, &mut y).map_err(|e| Fail::new("read", format!("A part of the source can't be read, at byte {at}: {e}.")))?;
            for (i, (p, q)) in x.chunks(sector as usize).zip(y.chunks(sector as usize)).enumerate() {
                if p != q {
                    note(&mut list, at + i as u64 * sector, p.len() as u64);
                }
            }
        }
        at += len;
        meter.at(at);
    }
    // the part that only one of them has
    if a != b {
        note(&mut list, size, a.max(b) - size);
    }
    for (offset, length) in &list {
        job.row(json!({"offset": offset, "length": length}));
    }
    Ok(json!({"same": different == 0, "different": different}))
}
