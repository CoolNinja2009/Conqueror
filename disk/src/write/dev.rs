//! What the writer needs from a system: disks to read, one disk to write, and facts about them. The fence of rule 2 is here too.
//!
//! `Sys` has three forms: the real disks of Windows and Linux (`win.rs`, `linux.rs`), usual files (`files.rs`, only in a build for
//! tests) and the layer of the tests, which fails, lies and loses writes.
use std::any::Any;
use std::io;
use std::sync::Arc;

use crate::dev::{Aligned, Dev};
use super::purge::Wire;
use crate::job::Fail;

/// A file system that the system has mounted on a disk.
#[derive(Debug, Clone, Default)]
pub struct Mount {
    pub start: u64,
    pub length: u64,
    pub name: String,
}

/// What the system says about one disk.
#[derive(Debug, Clone, Default)]
pub struct Facts {
    /// Each serial number that the system knows for this disk. A request names one of them.
    pub serials: Vec<String>,
    pub model: String,
    pub size: u64,
    pub sector: u32,
    /// The disk of the running system, or a disk with its page file or swap.
    pub system: bool,
    /// The ranges (offset, length) of this disk that the running system uses. None: not known.
    pub system_parts: Option<Vec<(u64, u64)>>,
    pub read_only: bool,
    pub mounted: Vec<Mount>,
    /// Another disk of the system has the same identity.
    pub twin: bool,
    /// The disk has flash memory and no moving parts. None: not known.
    pub solid: Option<bool>,
}

/// One disk that a job writes to. All offsets and lengths are whole sectors, and the memory is an `Aligned`.
pub trait WriteDev: Send + Sync {
    fn size(&self) -> u64;
    fn sector(&self) -> u32;
    /// Reads past the cache of the system.
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()>;
    fn write_at(&self, offset: u64, buf: &[u8]) -> io::Result<()>;
    fn flush(&self) -> io::Result<()>;
    /// Locks and dismounts each volume that has bytes in these ranges. The locks end when the device closes.
    fn lock(&self, ranges: &[(u64, u64)]) -> Result<(), Fail>;
    /// The system forgets the partitions of the disk.
    fn forget(&self) -> Result<(), Fail>;
    /// The system reads the table again.
    fn reread(&self) -> Result<(), Fail>;
}

pub trait Sys: Sync {
    fn facts(&self, path: &str) -> Result<Facts, Fail>;
    /// Open for reading only.
    fn open(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail>;
    fn open_write(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail>;
    /// For a change of some partitions: the volumes of the other ones stay in use. `lock` gets the ranges of the change, and `reread` gives
    /// the code "busy" when the system reads the table later.
    fn open_shared(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
        self.open_write(path, sector)
    }
    /// A shadow copy or a locked file system in the place of a partition of the source. Open for reading only.
    fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail>;
    /// True when the two paths name one disk.
    fn same(&self, a: &str, b: &str) -> bool;
    /// The ranges (offset, length) of the disk with the volume of this file. Empty: the file is on another disk, or it is not known. The lock
    /// of the volume fails then, because the file is open.
    fn holds(&self, _file: &str, _disk: &str) -> Vec<(u64, u64)> {
        Vec::new()
    }
    /// Locks a mounted file system of a source disk, without write access. The lock ends when the value is dropped.
    fn lock_source(&self, path: &str, mount: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail>;
    /// The path for the commands of the disk itself (`purge`). The error tells a person why there is none.
    fn commands(&self, _path: &str) -> Result<Wire, Fail> {
        Err(Fail::unsupported("The system doesn't let programs send this command to the disk."))
    }
    /// What happens with a mounted file system of a target before a change of its partition. An error: a program needs it.
    fn free_target(&self, path: &str, mount: &Mount) -> Result<String, Fail> {
        self.lock_source(path, mount).map(|_| format!("Conqueror locks {} during the change. Programs can't use it then.", mount.name))
    }
    /// What the operations that change how the PC starts need (pc_start.rs). None: a system without them, and each test system
    /// that does not ask for them.
    fn pc_start(&self) -> Option<&dyn super::pc_start::Host> {
        None
    }
    /// Fills `buf` with random bytes.
    fn random(&self, buf: &mut [u8]) -> Result<(), Fail>;
}

/// The only way from the engine to a disk that it writes: a write outside of the ranges of the plan does not go to the disk.
pub struct Fence {
    dev: Box<dyn WriteDev>,
    /// (offset, length), sorted and without overlap.
    permits: Vec<(u64, u64)>,
    /// A write went to the disk. It can have changed the disk also when it failed.
    tried: std::sync::atomic::AtomicBool,
}

impl Fence {
    pub fn new(dev: Box<dyn WriteDev>, mut ranges: Vec<(u64, u64)>) -> Fence {
        ranges.sort_unstable();
        let mut permits: Vec<(u64, u64)> = Vec::new();
        for (at, len) in ranges {
            let end = at.saturating_add(len);
            match permits.last_mut() {
                Some(last) if at <= last.0 + last.1 => last.1 = last.1.max(end - last.0),
                _ => permits.push((at, len)),
            }
        }
        Fence { dev, permits, tried: Default::default() }
    }
    /// True after the first write, also a failed one.
    pub fn tried(&self) -> bool {
        self.tried.load(std::sync::atomic::Ordering::Relaxed)
    }
    pub fn size(&self) -> u64 {
        self.dev.size()
    }
    pub fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn whole(&self, offset: u64, len: usize) -> Result<u64, Fail> {
        let sector = u64::from(self.dev.sector().max(1));
        let end = offset.checked_add(len as u64).filter(|e| *e <= self.dev.size());
        match end {
            Some(e) if offset % sector == 0 && len as u64 % sector == 0 => Ok(e),
            _ => Err(Fail::new("engine", format!("A range is not on the disk or not in whole sectors: {offset}, {len}."))),
        }
    }
    pub fn write(&self, offset: u64, buf: &[u8]) -> Result<(), Fail> {
        self.put(offset, buf)?.map_err(|e| Fail::new("io", format!("The target disk didn't take a write at {offset}: {e}")))
    }
    /// A write that tells the error of the disk apart from a write that the plan does not permit.
    pub fn put(&self, offset: u64, buf: &[u8]) -> Result<io::Result<()>, Fail> {
        let end = self.whole(offset, buf.len())?;
        let i = self.permits.partition_point(|p| p.0 <= offset);
        if !i.checked_sub(1).is_some_and(|i| end <= self.permits[i].0 + self.permits[i].1) {
            return Err(Fail::new("engine", format!("A write at {offset} is outside of the plan. Nothing was written there.")));
        }
        self.tried.store(true, std::sync::atomic::Ordering::Relaxed);
        Ok(self.dev.write_at(offset, buf))
    }
    /// A read that tells the error of the disk apart from a fault of the program.
    pub fn get(&self, offset: u64, buf: &mut [u8]) -> Result<io::Result<()>, Fail> {
        self.whole(offset, buf.len())?;
        Ok(self.dev.read_at(offset, buf))
    }
    pub fn read(&self, offset: u64, len: usize) -> Result<Aligned, Fail> {
        self.whole(offset, len)?;
        let mut buf = Aligned::new(len);
        self.dev.read_at(offset, &mut buf).map_err(|e| Fail::new("io", format!("The target disk can't be read at {offset}: {e}")))?;
        Ok(buf)
    }
    pub fn flush(&self) -> Result<(), Fail> {
        self.dev.flush().map_err(|e| Fail::new("io", format!("The target disk didn't save its data: {e}")))
    }
    pub fn lock(&self, ranges: &[(u64, u64)]) -> Result<(), Fail> {
        self.dev.lock(ranges)
    }
    pub fn forget(&self) -> Result<(), Fail> {
        self.dev.forget()
    }
    pub fn reread(&self) -> Result<(), Fail> {
        self.dev.reread()
    }
}

/// The disk that a `Fence` writes, as a `Dev` for the readers of tables.
pub struct Reading<'a>(pub &'a dyn WriteDev);
impl Dev for Reading<'_> {
    fn size(&self) -> u64 {
        self.0.size()
    }
    fn sector(&self) -> u32 {
        self.0.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        self.0.read_at(offset, buf)
    }
}
