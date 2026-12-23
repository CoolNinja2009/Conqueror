//! QCOW2 version 2 and 3, read only, with zlib and zstd clusters. A backing file, encryption, an external data file and
//! extended L2 entries are not supported.
use std::io::{self, Read};
use std::sync::Mutex;

use miniz_oxide::inflate::core::{decompress, inflate_flags, DecompressorOxide};

use super::{be32, be64, damaged, pieces, unsupported, within, Hole, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::job::Fail;

const OFFSET: u64 = 0x00FF_FFFF_FFFF_FE00;
const COMPRESSED: u64 = 1 << 62;
const MOST_L1: u64 = 1 << 22;

pub struct Qcow2 {
    src: Src,
    bits: u32,
    size: u64,
    version: u32,
    zstd: bool,
    l1: Vec<u64>,
    /// The last L2 table: (offset, entries).
    l2: Mutex<(u64, Vec<u64>)>,
    /// The last compressed cluster: (number, bytes).
    cache: Mutex<(u64, Vec<u8>)>,
}

impl Qcow2 {
    pub fn open(src: Src) -> Result<Qcow2, Fail> {
        if src.size() < 72 {
            return Err(damaged("it is too short"));
        }
        let h = src.vec(0, src.size().min(112) as usize)?;
        let version = be32(&h, 4);
        if !h.starts_with(b"QFI\xfb") || !(2..=3).contains(&version) {
            return Err(damaged("the header is wrong"));
        }
        if be64(&h, 8) != 0 {
            return Err(unsupported("it needs a backing file"));
        }
        let bits = be32(&h, 20);
        let size = be64(&h, 24);
        if !(9..=21).contains(&bits) || size > MOST_SIZE {
            return Err(damaged("the cluster size or the disk size is wrong"));
        }
        if be32(&h, 32) != 0 {
            return Err(unsupported("it is encrypted"));
        }
        let mut zstd = false;
        if version == 3 {
            let features = be64(&h, 72);
            if features & 2 != 0 {
                return Err(damaged("it is marked as corrupt"));
            }
            if features & 4 != 0 {
                return Err(unsupported("its data is in another file"));
            }
            if features & 16 != 0 {
                return Err(unsupported("it has extended L2 entries"));
            }
            if features & !0x1F != 0 {
                return Err(unsupported("it uses a newer feature of the format"));
            }
            if features & 8 != 0 && be32(&h, 100) > 104 {
                zstd = match h.get(104) {
                    Some(0) => false,
                    Some(1) => true,
                    _ => return Err(unsupported("its compression is unknown")),
                };
            }
        }
        let (l1_size, l1_at) = (u64::from(be32(&h, 36)), be64(&h, 40));
        // one entry of L1 covers one cluster of L2 entries
        let need = size.div_ceil(1u64 << (bits + bits - 3));
        if l1_size < need || need > MOST_L1 || l1_at.checked_add(need * 8).is_none_or(|e| e > src.size()) {
            return Err(damaged("the L1 table is wrong"));
        }
        let raw = src.vec(l1_at, (need * 8) as usize)?;
        let l1 = raw.as_chunks::<8>().0.iter().map(|c| u64::from_be_bytes(*c)).collect();
        Ok(Qcow2 { src, bits, size, version, zstd, l1, l2: Mutex::new((0, Vec::new())), cache: Mutex::new((u64::MAX, Vec::new())) })
    }

    /// The L2 entry of a cluster. 0: not allocated.
    fn entry(&self, cluster: u64) -> io::Result<u64> {
        let per = 1u64 << (self.bits - 3);
        let at = usize::try_from(cluster / per).ok().and_then(|i| self.l1.get(i)).map_or(0, |e| e & OFFSET);
        if at == 0 {
            return Ok(0);
        }
        let mut l2 = self.l2.lock().map_err(|_| io::Error::other("lock"))?;
        if l2.0 != at {
            let raw = self.src.vec(at, 1 << self.bits)?;
            *l2 = (at, raw.as_chunks::<8>().0.iter().map(|c| u64::from_be_bytes(*c)).collect());
        }
        Ok(l2.1.get((cluster % per) as usize).copied().unwrap_or(0))
    }

    fn zero_entry(&self, e: u64) -> bool {
        e & COMPRESSED == 0 && (e & OFFSET == 0 || (self.version == 3 && e & 1 != 0))
    }

    fn unpack(&self, e: u64) -> io::Result<Vec<u8>> {
        let wrong = || super::bad("a compressed cluster is wrong");
        let x = 62 - (self.bits - 8);
        let at = e & ((1u64 << x) - 1);
        let sectors = (e >> x) & ((1u64 << (self.bits - 8)) - 1);
        // the data ends somewhere in the last sector
        let len = ((sectors + 1) * 512 - (at & 511)).min(self.src.size().saturating_sub(at));
        let data = self.src.vec(at, len as usize)?;
        let mut out = vec![0; 1 << self.bits];
        if self.zstd {
            let mut d = zstd::stream::read::Decoder::new(data.as_slice()).map_err(|_| wrong())?.single_frame();
            d.read_exact(&mut out).map_err(|_| wrong())?;
        } else {
            let mut d = Box::<DecompressorOxide>::default();
            let (_, _, written) = decompress(&mut d, &data, &mut out, 0, inflate_flags::TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            // the stream can go on past the cluster in a damaged file: only a full cluster counts
            if written != out.len() {
                return Err(wrong());
            }
        }
        Ok(out)
    }
}

impl Dev for Qcow2 {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        for (c, inside, out) in pieces(offset, buf, 1 << self.bits) {
            let e = self.entry(c)?;
            if self.zero_entry(e) {
                out.fill(0);
            } else if e & COMPRESSED == 0 {
                self.src.read((e & OFFSET) + inside, out)?;
            } else {
                let mut cache = self.cache.lock().map_err(|_| io::Error::other("lock"))?;
                if cache.0 != c {
                    *cache = (c, self.unpack(e)?);
                }
                out.copy_from_slice(&cache.1[inside as usize..inside as usize + out.len()]);
            }
        }
        Ok(())
    }
}

impl Image for Qcow2 {
    fn info(&self) -> Info {
        Info { format: "qcow2", kind: "dynamic", file_size: self.src.size(), parts: 1, block: 1 << self.bits, ..Default::default() }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let mut clusters = offset >> self.bits..offset.saturating_add(length).div_ceil(1 << self.bits);
        clusters.all(|c| self.entry(c).is_ok_and(|e| self.zero_entry(e))).then_some(Hole::Zero)
    }
}
