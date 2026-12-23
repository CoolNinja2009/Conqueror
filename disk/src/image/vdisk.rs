//! New virtual disks, a larger size for VHD and VHDX, and a smaller copy (compact).
use std::fs::{File, OpenOptions};
use std::path::Path;

use serde_json::{json, Value};

use super::make::{self, DiskWriter, Source, Target};
use super::out::{space, Outputs};
use super::{vhd, vhdx, Spec, Src};
use crate::dev::Dev;
use crate::job::{Fail, Job};

pub fn new_disk(path: &Path, format: &str, fixed: bool, size: u64) -> Result<Value, Fail> {
    if size == 0 || !size.is_multiple_of(512) || size > super::MOST_SIZE {
        return Err(Fail::protocol("The size is not a possible number of sectors."));
    }
    let folder = path.parent().ok_or_else(|| Fail::protocol("The target has no folder."))?;
    let (free, fat32) = space(folder)?;
    let need = if fixed { size } else { 8 << 20 };
    if need > free {
        return Err(Fail::new("no_space", "There isn't enough free space for the disk."));
    }
    if fat32 && (fixed || format == "raw") && size > u64::from(u32::MAX) {
        return Err(Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
    }
    let mut out = Outputs::default();
    match format {
        "raw" => {
            let f = out.create(path)?;
            if fixed {
                allocate(&f, size)?;
            } else {
                make::sparse(&f);
                f.set_len(size)?;
            }
            f.sync_all()?;
        }
        "vhd" => {
            vhd::possible(size, 512)?;
            Box::new(vhd::Writer::new(out.create(path)?, size, fixed)?).finish()?;
        }
        "vhdx" => {
            vhdx::possible(size, 512)?;
            Box::new(vhdx::Writer::new(out.create(path)?, size, 512, fixed)?).finish()?;
        }
        _ => return Err(Fail::unsupported("Conqueror can only make raw, VHD and VHDX disks.")),
    }
    let file_size = out.bytes();
    out.commit()?;
    Ok(json!({"file_size": file_size}))
}

/// Gives the file all its space.
fn allocate(f: &File, size: u64) -> Result<(), Fail> {
    #[cfg(target_os = "linux")]
    {
        // SAFETY: the call takes only numbers.
        let r = unsafe { libc::posix_fallocate(std::os::fd::AsRawFd::as_raw_fd(f), 0, size as libc::off_t) };
        if r != 0 {
            return Err(std::io::Error::from_raw_os_error(r).into());
        }
    }
    f.set_len(size)?;
    Ok(())
}

/// The file, open for writing, while no other program uses it.
fn lock(path: &Path) -> Result<File, Fail> {
    let in_use = || Fail::new("in_use", "Another program uses this file.");
    let mut o = OpenOptions::new();
    o.read(true).write(true);
    #[cfg(windows)]
    std::os::windows::fs::OpenOptionsExt::share_mode(&mut o, 0);
    let f = o.open(path).map_err(|e| if cfg!(windows) && e.raw_os_error() == Some(32) { in_use() } else { e.into() })?;
    #[cfg(unix)]
    {
        // SAFETY: the call takes only numbers.
        if unsafe { libc::flock(std::os::fd::AsRawFd::as_raw_fd(&f), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(in_use());
        }
    }
    Ok(f)
}

pub fn resize(spec: &Spec, size: u64) -> Result<Value, Fail> {
    let file = lock(&spec.path)?;
    // the readers use the same handle: no other one can open the file now
    let src = Src::from_file(file.try_clone()?)?;
    let head = src.vec(0, src.size().min(8) as usize)?;
    let only = || Fail::unsupported("Only VHD and VHDX disks can get a larger size.");
    let larger = |old: u64, sector: u32| {
        if size <= old {
            return Err(Fail::unsupported("A disk can only get a larger size."));
        }
        if !size.is_multiple_of(u64::from(sector)) || size > super::MOST_SIZE {
            return Err(Fail::protocol("The size is not a possible number of sectors."));
        }
        let (free, fat32) = space(spec.path.parent().unwrap_or(Path::new(".")))?;
        Ok((free, fat32))
    };
    let room = |(free, fat32): (u64, bool), fixed: bool, old: u64| {
        if fixed && size - old > free {
            return Err(Fail::new("no_space", "There isn't enough free space."));
        }
        if fixed && fat32 && size > u64::from(u32::MAX) - (8 << 20) {
            return Err(Fail::new("too_large", "The disk is on FAT32, which can't hold a file of 4 GB or more."));
        }
        Ok(())
    };
    if head.starts_with(b"vhdxfile") {
        let image = vhdx::Vhdx::open(src)?;
        let old = image.size();
        room(larger(old, image.sector())?, image.is_fixed(), old)?;
        vhdx::grow(&file, image, size)?;
    } else if src.size() >= 512 && src.vec(src.size() - 512, 8)? == b"conectix" {
        let image = vhd::Vhd::open(src)?;
        let old = image.size();
        room(larger(old, 512)?, image.is_fixed(), old)?;
        vhd::grow(&file, image, size)?;
    } else {
        return Err(only());
    }
    Ok(json!({"size": size}))
}

/// A new, dynamic copy without zeros and without the blocks that no file system uses.
pub fn compact(job: &Job, spec: &Spec, target: &Path, check: bool) -> Result<Value, Fail> {
    let image: super::Shared = super::open(spec, false)?.into();
    let info = image.info();
    if !["raw", "vhd", "vhdx", "cqimg"].contains(&info.format) {
        return Err(Fail::unsupported("Conqueror can't write this format. Convert the disk to VHDX."));
    }
    let mut source = Source::image(image.clone());
    source.unused = make::unused_ranges(job, &source.dev, None, &[], true)?;
    let meta = info.meta.clone();
    let t = Target { path: target, format: info.format, fixed: false, password: spec.password.as_ref().map(|p| p.as_str()), level: 3, part_size: 0, base: None };
    let made = make::make(job, &source, &t, &meta, check, false, &|| false)?;
    Ok(json!({"before": info.file_size, "after": made.file_size}))
}
