//! `sectors`: the bytes of some sectors, for the sector viewer.
use crate::dev::Aligned;
use crate::job::{Fail, Job};
use serde_json::{json, Value};
use std::fmt::Write;

const MOST: u64 = 16 * 1024;

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&["offset", "length"])?;
    let (offset, length) = (job.num("offset", 0)?, job.num("length", 512)?);
    let dev = job.open()?;
    let sector = u64::from(dev.sector());
    if offset % sector != 0 || length % sector != 0 || length == 0 || length > MOST {
        return Err(Fail::protocol("The range is not whole sectors."));
    }
    if offset.checked_add(length).is_none_or(|e| e > dev.size()) {
        return Err(Fail::protocol("The range is not on the disk."));
    }
    let mut buf = Aligned::new(length as usize);
    dev.read_at(offset, &mut buf)?;
    let mut hex = String::with_capacity(buf.len() * 2);
    for b in buf.iter() {
        let _ = write!(hex, "{b:02x}");
    }
    Ok(json!({"offset": offset, "hex": hex}))
}
