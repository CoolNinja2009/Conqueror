//! VDI of VirtualBox, version 1.1, read only: dynamic and fixed disks. A disk that needs a parent is not supported.
use std::io;

use super::{damaged, pieces, unsupported, within, Hole, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::job::Fail;
use crate::fs::{u32le, u64le};

const FREE: u32 = u32::MAX;
const ZERO: u32 = u32::MAX - 1;
const MOST_BLOCKS: u64 = 1 << 24;

pub struct Vdi {
    src: Src,
    size: u64,
    block: u64,
    /// The bytes before the data of each block in the file.
    extra: u64,
    data: u64,
    fixed: bool,
    uuid: String,
    map: Vec<u32>,
}

/// True for the first 512 bytes of a VDI file.
pub fn is(head: &[u8]) -> bool {
    head.len() >= 512 && u32le(head, 0x40) == 0xBEDA_107F
}

impl Vdi {
    pub fn open(src: Src) -> Result<Vdi, Fail> {
        if src.size() < 512 {
            return Err(damaged("it is too short"));
        }
        let h = src.vec(0, 512)?;
        if !is(&h) {
            return Err(damaged("the header is wrong"));
        }
        if u32le(&h, 0x44) >> 16 != 1 {
            return Err(unsupported("its version of VDI is unknown"));
        }
        let fixed = match u32le(&h, 0x4C) {
            1 => false,
            2 => true,
            3 | 4 => return Err(unsupported("it needs another VDI file. Merge its snapshots in VirtualBox first")),
            _ => return Err(damaged("the kind of the disk is wrong")),
        };
        if h[0x1A8..0x1C8].iter().any(|b| *b != 0) {
            return Err(unsupported("it needs another VDI file. Merge its snapshots in VirtualBox first"));
        }
        let (map_at, data) = (u64::from(u32le(&h, 0x154)), u64::from(u32le(&h, 0x158)));
        if u32le(&h, 0x168) != 512 {
            return Err(unsupported("its sectors do not have 512 bytes"));
        }
        let size = u64le(&h, 0x170);
        let (block, extra, count) = (u64::from(u32le(&h, 0x178)), u64::from(u32le(&h, 0x17C)), u64::from(u32le(&h, 0x180)));
        if !block.is_power_of_two() || !(4096..=1 << 28).contains(&block) || extra > block || size == 0 || size > MOST_SIZE || !size.is_multiple_of(512) {
            return Err(damaged("the block size or the disk size is wrong"));
        }
        let need = size.div_ceil(block);
        if count < need || need > MOST_BLOCKS || map_at < 0x190 || map_at + need * 4 > data {
            return Err(damaged("the block map is wrong"));
        }
        let map: Vec<u32> = src.vec(map_at, (need * 4) as usize)?.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)).collect();
        for e in map.iter().filter(|e| **e < ZERO) {
            if u64::from(*e) >= count {
                return Err(damaged("a block is outside the file"));
            }
        }
        Ok(Vdi { src, size, block, extra, data, fixed, uuid: super::hex(&h[0x188..0x198]), map })
    }

    fn entry(&self, i: u64) -> u32 {
        usize::try_from(i).ok().and_then(|i| self.map.get(i)).copied().unwrap_or(FREE)
    }
}

impl Dev for Vdi {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        for (i, inside, out) in pieces(offset, buf, self.block) {
            match self.entry(i) {
                FREE | ZERO => out.fill(0),
                e => self.src.read(self.data + u64::from(e) * (self.block + self.extra) + self.extra + inside, out)?,
            }
        }
        Ok(())
    }
}

impl Image for Vdi {
    fn info(&self) -> Info {
        let kind = if self.fixed { "fixed" } else { "dynamic" };
        Info { format: "vdi", kind, file_size: self.src.size(), parts: 1, block: self.block as u32, uuid: Some(self.uuid.clone()), ..Default::default() }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let mut blocks = offset / self.block..offset.saturating_add(length).div_ceil(self.block);
        blocks.all(|i| self.entry(i) >= ZERO).then_some(Hole::Zero)
    }
}
