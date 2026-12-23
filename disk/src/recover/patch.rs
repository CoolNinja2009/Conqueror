//! A device with some bytes in memory in the place of its own, so a reader sees a repaired file system and the disk stays as it is.
use std::io;
use std::sync::Arc;

use crate::dev::Dev;

pub struct Patch {
    dev: Arc<dyn Dev>,
    /// (offset, bytes): whole sectors. A later one is on top.
    parts: Vec<(u64, Vec<u8>)>,
}

impl Patch {
    pub fn new(dev: Arc<dyn Dev>, parts: Vec<(u64, Vec<u8>)>) -> Patch {
        Patch { dev, parts }
    }
    fn over(&self, offset: u64, buf: &mut [u8]) {
        let end = offset + buf.len() as u64;
        for (at, data) in &self.parts {
            let (from, to) = (offset.max(*at), end.min(at + data.len() as u64));
            if from < to {
                buf[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&data[(from - at) as usize..(to - at) as usize]);
            }
        }
    }
    fn covers(&self, offset: u64, len: u64) -> bool {
        self.parts.iter().any(|(at, data)| *at <= offset && offset + len <= at + data.len() as u64)
    }
}

impl Dev for Patch {
    fn size(&self) -> u64 {
        self.dev.size()
    }
    fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if let Err(e) = self.dev.read_at(offset, buf) {
            // a patch is also there for a sector that the disk can't read
            let sector = self.dev.sector().max(1) as usize;
            if offset.checked_add(buf.len() as u64).is_none_or(|e| e > self.size()) || !self.parts.iter().any(|(at, d)| *at < offset + buf.len() as u64 && offset < at + d.len() as u64) {
                return Err(e);
            }
            let mut one = crate::dev::Aligned::new(sector);
            for (i, piece) in buf.chunks_mut(sector).enumerate() {
                let at = offset + (i * sector) as u64;
                if !self.covers(at, piece.len() as u64) {
                    self.dev.read_at(at, &mut one[..piece.len()])?;
                    piece.copy_from_slice(&one[..piece.len()]);
                }
            }
        }
        self.over(offset, buf);
        Ok(())
    }
}
