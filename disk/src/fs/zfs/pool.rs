//! The lower part of ZFS: labels, uberblocks, block pointers, objects and ZAP (the tables of names). Each block is checked with its checksum.
use super::codec::*;
use super::*;

pub(super) const LABEL: u64 = 256 << 10;
/// Where the packed list of a label starts, and its length with the checksum.
const CONFIG: u64 = 16 << 10;
const CONFIG_SIZE: usize = 112 << 10;
const RING: u64 = 128 << 10;
/// The place 0 of a block pointer is after the two first labels and the boot block.
const FIRST: u64 = 4 << 20;
/// The mark in front of a checksum inside a block.
const SEAL: u64 = 0x0210_da7a_b10c_7a11;
const UBERBLOCK: u64 = 0x00ba_b10c;
const BLOCK_MOST: u64 = 16 << 20;
const CACHE: usize = 48 << 20;
/// The most names in one table.
const NAMES: usize = 1 << 22;

/// The content of a block. `big`: a big-endian computer wrote its numbers.
pub(super) struct Block {
    pub data: Vec<u8>,
    pub big: bool,
}
impl Block {
    pub fn n16(&self, at: usize) -> u16 {
        if self.big { u16be(&self.data, at) } else { u16le(&self.data, at) }
    }
    pub fn n32(&self, at: usize) -> u32 {
        if self.big { u32be(&self.data, at) } else { u32le(&self.data, at) }
    }
    pub fn n64(&self, at: usize) -> u64 {
        if self.big { u64be(&self.data, at) } else { u64le(&self.data, at) }
    }
}

/// A block pointer: three places, the properties, the times and the checksum.
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub(super) struct Bp([u64; 16]);
impl Bp {
    pub fn at(b: &Block, at: usize) -> Bp {
        Bp(std::array::from_fn(|i| b.n64(at + i * 8)))
    }
    fn bits(&self, at: u32, count: u32) -> u64 {
        self.0[6] >> at & ((1 << count) - 1)
    }
    /// The content is in the pointer itself.
    pub fn embedded(&self) -> bool {
        self.bits(39, 1) != 0
    }
    pub fn hole(&self) -> bool {
        !self.embedded() && self.0[0] == 0 && self.0[1] == 0
    }
    /// The length of the content.
    pub fn size(&self) -> u64 {
        if self.embedded() { self.bits(0, 25) + 1 } else { (self.bits(0, 16) + 1) * 512 }
    }
    /// The length on the disk.
    pub fn stored(&self) -> u64 {
        if self.embedded() { self.bits(25, 7) + 1 } else { (self.bits(16, 16) + 1) * 512 }
    }
    fn method(&self) -> u64 {
        self.bits(32, 7)
    }
    pub fn compressed(&self) -> bool {
        self.method() != 2
    }
    fn check(&self) -> u64 {
        self.bits(40, 8)
    }
    pub fn level(&self) -> u64 {
        self.bits(56, 5)
    }
    pub fn encrypted(&self) -> bool {
        self.bits(61, 1) != 0
    }
    fn big(&self) -> bool {
        self.bits(63, 1) == 0
    }
    fn birth(&self) -> u64 {
        if self.0[9] != 0 { self.0[9] } else { self.0[10] }
    }
    pub fn gang(&self) -> bool {
        !self.embedded() && self.0[1] >> 63 != 0
    }
    /// The copies that are there: (device, place in it before `FIRST`, gang).
    fn copies(&self) -> impl Iterator<Item = (u64, u64, bool)> + '_ {
        (0..3).map(|i| (self.0[i * 2], self.0[i * 2 + 1])).filter(|c| *c != (0, 0)).map(|(a, b)| (a >> 32 & 0xff_ffff, (b << 1 >> 1).saturating_mul(512), b >> 63 != 0))
    }
    fn sum(&self) -> Sum {
        [self.0[12], self.0[13], self.0[14], self.0[15]]
    }
}

/// The blocks that were read, up to a number of bytes.
#[derive(Default)]
struct Store {
    map: std::collections::HashMap<Bp, Arc<Block>>,
    bytes: usize,
}

pub(super) struct Pool {
    pub dev: Arc<dyn Dev>,
    pub name: String,
    /// The number of this device in the pool.
    vdev: u64,
    shift: u32,
    pub txg: u64,
    pub salt: Option<[u8; 32]>,
    store: Mutex<Store>,
    /// The block of a file that was read last.
    last: Mutex<Option<(Bp, Arc<Block>)>>,
}

/// The text for a pool with content that is not on this device.
pub(super) fn elsewhere() -> Fail {
    Fail::unsupported("This ZFS pool is on more than one device. Conqueror can only read a pool on one device or on a mirror.")
}

/// Checks a block with its checksum inside: at its end, or at `seal`. Gives the byte order. `verifier` is what was in the place of the checksum.
fn sealed(b: &[u8], seal: usize, verifier: Sum, sum: impl Fn(&[u8], bool) -> Sum) -> Option<bool> {
    let big = match u64le(b, seal) {
        SEAL => false,
        x if x.swap_bytes() == SEAL => true,
        _ => return None,
    };
    let bytes = |n: u64| if big { n.to_be_bytes() } else { n.to_le_bytes() };
    let mut c = b.to_vec();
    let place = c.get_mut(seal + 8..seal + 40)?;
    for (to, n) in place.as_chunks_mut::<8>().0.iter_mut().zip(verifier) {
        *to = bytes(n);
    }
    let want = sum(&c, big).map(bytes);
    (b[seal + 8..seal + 40] == *want.as_flattened()).then_some(big)
}

/// The labels of a device: two at its start and two at its end.
fn labels(size: u64) -> [u64; 4] {
    let end = size / LABEL * LABEL;
    [0, LABEL, end.saturating_sub(2 * LABEL), end.saturating_sub(LABEL)]
}

/// True when the first or the second label is there. The labels at the end can be old ones, below a new file system.
pub(super) fn looks_like(dev: &dyn Dev) -> bool {
    let size = dev.size();
    size > FIRST && labels(size)[..2].iter().any(|at| {
        let head = read_bytes(dev, at + CONFIG, 12).unwrap_or_default();
        let seal = read_bytes(dev, at + RING - 40, 8).unwrap_or_default();
        // XDR, a byte order, two free bytes, version 0 and unique names
        matches!(head[..], [1, 0 | 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1]) && [u64le(&seal, 0), u64be(&seal, 0)].contains(&SEAL)
    })
}

/// The state of a pool that an uberblock describes.
pub(super) struct State {
    pub txg: u64,
    time: u64,
    version: u64,
    pub root: Bp,
}

/// The newest label, and all correct uberblocks of this pool from the newest to the oldest.
pub(super) fn read_labels(dev: &dyn Dev) -> Result<(List, Vec<State>), Fail> {
    let mut found: Vec<(u64, List)> = Vec::new();
    for at in labels(dev.size()) {
        let Ok(b) = read_bytes(dev, at + CONFIG, CONFIG_SIZE) else { continue };
        if sealed(&b, CONFIG_SIZE - 40, [at + CONFIG, 0, 0, 0], |b, _| sha256(b)).is_some() {
            found.extend(packed_list(&b).map(|l| (at, l)));
        }
    }
    let best = found.iter().enumerate().max_by_key(|(i, (_, l))| (l.number("txg"), usize::MAX - i)).map(|(i, _)| i).ok_or_else(|| damaged("no label of ZFS is correct"))?;
    let same = |l: &List| ["pool_guid", "guid"].iter().all(|n| l.number(n) == found[best].1.number(n));
    let shift = found[best].1.lists("vdev_tree").first().and_then(|v| v.number("ashift")).unwrap_or(9).clamp(10, 13);
    let mut states: Vec<State> = Vec::new();
    for (at, _) in found.iter().filter(|(_, l)| same(l)) {
        for n in 0..RING >> shift {
            let place = at + RING + (n << shift);
            let Ok(b) = read_bytes(dev, place, 1 << shift) else { continue };
            if ![u64le(&b, 0), u64be(&b, 0)].contains(&UBERBLOCK) {
                continue;
            }
            let Some(big) = sealed(&b, b.len() - 40, [place, 0, 0, 0], |b, _| sha256(b)) else { continue };
            let b = Block { data: b, big };
            let s = State { txg: b.n64(16), time: b.n64(32), version: b.n64(8), root: Bp::at(&b, 40) };
            if b.n64(0) == UBERBLOCK && !states.iter().any(|x| (x.txg, x.root) == (s.txg, s.root)) {
                states.push(s);
            }
        }
    }
    states.sort_by_key(|s| std::cmp::Reverse((s.txg, s.time)));
    Ok((found.swap_remove(best).1, states))
}

impl Pool {
    pub fn new(dev: Arc<dyn Dev>, name: String, vdev: u64, shift: u32, state: &State) -> Result<Pool, Fail> {
        if !matches!(state.version, 1..=28 | 5000) {
            return Err(Fail::unsupported("This ZFS pool has a version that Conqueror does not know."));
        }
        Ok(Pool { dev, name, vdev, shift, txg: state.txg, salt: None, store: Mutex::default(), last: Mutex::default() })
    }

    /// The content of a block of the pool itself. It stays in memory for the next reads.
    pub fn meta(&self, bp: &Bp) -> Result<Arc<Block>, Fail> {
        if let Some(b) = lock(&self.store).map.get(bp) {
            return Ok(b.clone());
        }
        let b = Arc::new(self.load(bp)?);
        let mut store = lock(&self.store);
        if store.bytes + b.data.len() > CACHE {
            *store = Store::default();
        }
        if store.map.insert(*bp, b.clone()).is_none() {
            store.bytes += b.data.len() + 256;
        }
        Ok(b)
    }

    /// The content of a block of a file. Only the last one stays in memory.
    fn data(&self, bp: &Bp) -> Result<Arc<Block>, Fail> {
        if let Some((_, b)) = lock(&self.last).as_ref().filter(|l| l.0 == *bp) {
            return Ok(b.clone());
        }
        let b = Arc::new(self.load(bp)?);
        *lock(&self.last) = Some((*bp, b.clone()));
        Ok(b)
    }

    fn load(&self, bp: &Bp) -> Result<Block, Fail> {
        let size = bp.size();
        if size > BLOCK_MOST {
            return Err(damaged("a block of ZFS is too large"));
        }
        if bp.embedded() {
            match bp.check() {
                0 => {}
                2 => return Err(Fail::unsupported("The content of this file is not in the pool, because a program redacted it.")),
                _ => return Err(damaged("a block pointer of ZFS is wrong")),
            }
            let all: Vec<u8> = (0..16).filter(|i| *i != 6 && *i != 10).flat_map(|i| bp.0[i].to_le_bytes()).collect();
            let part = all.get(..bp.stored() as usize).ok_or_else(|| damaged("a block pointer of ZFS is wrong"))?;
            return Ok(Block { data: unpack(bp.method(), part, size as usize)?, big: bp.big() });
        }
        self.raw(bp, 0, &|b| unpack(bp.method(), &b, size as usize)).map(|data| Block { data, big: bp.big() })
    }

    /// The bytes of a block on the disk, after `then` accepted them. An error of one copy leads to the next copy.
    fn raw(&self, bp: &Bp, depth: u32, then: &dyn Fn(Vec<u8>) -> Result<Vec<u8>, Fail>) -> Result<Vec<u8>, Fail> {
        if bp.encrypted() {
            return Err(Fail::unsupported("The content is encrypted."));
        }
        let (mut fail, mut away) = (None, false);
        for (vdev, place, gang) in bp.copies() {
            if vdev != self.vdev {
                away = true;
                continue;
            }
            let b = if gang { self.gang(bp, place, depth) } else { self.checked(bp, place) };
            match b.and_then(then) {
                Ok(b) => return Ok(b),
                // what the reader does not know is the same in each copy
                Err(e) if e.code == "unsupported" => return Err(e),
                Err(e) => fail = Some(e),
            }
        }
        Err(match fail {
            Some(e) => e,
            None if away => elsewhere(),
            None => damaged("a block of ZFS is not there"),
        })
    }

    fn read(&self, place: u64, len: usize) -> Result<Vec<u8>, Fail> {
        let at = place.checked_add(FIRST).filter(|a| a.checked_add(len as u64).is_some_and(|e| e <= self.dev.size()));
        Ok(read_bytes(&*self.dev, at.ok_or_else(|| damaged("a block of ZFS is past the end"))?, len)?)
    }

    fn checked(&self, bp: &Bp, place: u64) -> Result<Vec<u8>, Fail> {
        let b = self.read(place, bp.stored() as usize)?;
        match checksum(bp.check(), &b, bp.big(), self.salt.as_ref())? {
            Some(s) if s != bp.sum() => Err(damaged("a block of ZFS has a wrong checksum")),
            _ => Ok(b),
        }
    }

    /// A block in pieces: the head at `place` has the pointers to them.
    fn gang(&self, bp: &Bp, place: u64, depth: u32) -> Result<Vec<u8>, Fail> {
        let bad = || damaged("a block of ZFS in pieces is wrong");
        if depth > 8 {
            return Err(bad());
        }
        let verifier = bp.copies().next().map(|(vdev, at, _)| [vdev, at, bp.birth(), 0]).unwrap_or_default();
        // the head has 512 bytes, or one sector of the pool in newer pools
        let head = (9..=self.shift).find_map(|shift| {
            let b = self.read(place, 1 << shift).ok()?;
            sealed(&b, b.len() - 40, verifier, |b, _| sha256(b)).map(|big| Block { data: b, big })
        });
        let head = head.ok_or_else(bad)?;
        let whole = bp.stored() as usize;
        let mut out = Vec::new();
        for i in 0..(head.data.len() - 40) / 128 {
            let piece = Bp::at(&head, i * 128);
            if piece.hole() {
                continue;
            }
            if piece.embedded() || piece.stored() != piece.size() || out.len() + piece.stored() as usize > whole {
                return Err(bad());
            }
            out.extend(self.raw(&piece, depth + 1, &Ok)?);
        }
        if out.len() == whole { Ok(out) } else { Err(bad()) }
    }

    /// Where the first copy of a block is on this device. None: no copy is here.
    pub fn place(&self, bp: &Bp) -> Option<u64> {
        bp.copies().find(|c| c.0 == self.vdev).and_then(|c| c.1.checked_add(FIRST))
    }

    /// True when the log of a dataset has changes that are not in its folders. `limit`: a record of this transaction or a later one is such a change.
    pub fn log_waits(&self, head: &Block, at: usize) -> bool {
        let (claimed, replayed) = (head.n64(at), head.n64(at + 8));
        let limit = if claimed != 0 { claimed } else { self.txg.saturating_add(1) };
        let mut bp = Bp::at(head, at + 16);
        for _ in 0..4096 {
            if bp.hole() || bp.embedded() || bp.stored() > BLOCK_MOST {
                return false;
            }
            let Some((_, place, _)) = bp.copies().find(|c| c.0 == self.vdev) else { return true };
            let Ok(b) = self.read(place, bp.stored() as usize) else { return false };
            // the chain has 184 bytes: a free number, the next pointer, the used bytes and the checksum. It was at the end in old pools
            let new = bp.check() == 9;
            let chain = if new { 0 } else { b.len() - 184 };
            // the end of the log is a block that is not written yet
            let sum: fn(&[u8], bool) -> Sum = if new { fletcher4 } else { fletcher2 };
            let covered = if new {
                let used = if u64le(&b, 144) == SEAL { u64le(&b, 136) } else { u64be(&b, 136) };
                used.min(BLOCK_MOST).next_multiple_of(4096) as usize
            } else {
                b.len()
            };
            let Some(big) = b.get(..covered).filter(|b| b.len() >= 184).and_then(|c| sealed(c, chain + 144, bp.sum(), sum)) else { return false };
            let b = Block { data: b, big };
            let used = b.n64(chain + 136).min(b.data.len() as u64) as usize;
            let mut p = if new { 184 } else { 0 };
            while p + 32 <= used {
                let (length, txg, number) = (b.n64(p + 8), b.n64(p + 16), b.n64(p + 24));
                if length < 32 || length > (used - p) as u64 {
                    break;
                }
                if txg >= limit && number > replayed {
                    return true;
                }
                p += length as usize;
            }
            bp = Bp::at(&b, chain + 8);
        }
        true
    }
}

pub(super) fn lock<T>(m: &Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|p| p.into_inner())
}

/// The head of an object.
pub(super) struct Dnode {
    pub kind: u8,
    pub bonus_kind: u8,
    levels: u64,
    /// The binary logarithm of the pointers in a block of pointers.
    fan: u32,
    pub block: u64,
    last: u64,
    pointers: Vec<Bp>,
    pub bonus: Block,
    pub spill: Option<Bp>,
}
impl Dnode {
    /// None: the place is free, or it is damaged.
    pub fn at(b: &Block, at: usize) -> Option<Dnode> {
        let size = (usize::from(u8at(&b.data, at + 12)) + 1) * 512;
        let d = b.data.get(at..at.checked_add(size)?)?;
        let (kind, shift, levels, count) = (d[0], u32::from(d[1]), u64::from(d[2]), usize::from(d[3]));
        let block = u64::from(b.n16(at + 8)) * 512;
        let start = 64 + count * 128;
        let spill = d[7] & 4 != 0;
        let end = start + usize::from(b.n16(at + 10));
        if kind == 0 || !(8..=20).contains(&shift) || !(1..=20).contains(&levels) || !(1..=3).contains(&count) || block == 0 || block > BLOCK_MOST || end > size - if spill { 128 } else { 0 } {
            return None;
        }
        Some(Dnode {
            kind,
            bonus_kind: d[4],
            levels,
            fan: shift - 7,
            block,
            last: b.n64(at + 16),
            pointers: (0..count).map(|i| Bp::at(b, at + 64 + i * 128)).collect(),
            bonus: Block { data: d[start..end].to_vec(), big: b.big },
            spill: spill.then(|| Bp::at(b, at + size - 128)),
        })
    }

    /// The number of blocks below one pointer of this level, as a shift.
    fn span(&self, level: u64) -> u32 {
        (u64::from(self.fan) * level).min(64) as u32
    }

    /// The pointer of a block. None: a hole, which reads as zeros.
    fn pointer(&self, pool: &Pool, block: u64) -> Result<Option<Bp>, Fail> {
        let bad = || damaged("the blocks of a ZFS object are wrong");
        if block > self.last {
            return Ok(None);
        }
        let mut level = self.levels - 1;
        let top = block.checked_shr(self.span(level)).unwrap_or(0);
        let mut bp = *self.pointers.get(top as usize).ok_or_else(bad)?;
        while !bp.hole() {
            self.fits(&bp, level)?;
            if level == 0 {
                return Ok(Some(bp));
            }
            level -= 1;
            let i = block.checked_shr(self.span(level)).unwrap_or(0) & ((1 << self.fan) - 1);
            bp = Bp::at(&*pool.meta(&bp)?, i as usize * 128);
        }
        Ok(None)
    }

    /// The pointer has the level and the length that the object needs. A redacted block has no length.
    fn fits(&self, bp: &Bp, level: u64) -> Result<(), Fail> {
        let size = if level == 0 { self.block } else { 128 << self.fan };
        if bp.level() == level && (bp.size() == size || bp.embedded() && bp.check() == 2) { Ok(()) } else { Err(damaged("the blocks of a ZFS object are wrong")) }
    }

    /// A block of an object of the pool itself. A hole is damage there.
    pub fn meta(&self, pool: &Pool, block: u64) -> Result<Arc<Block>, Fail> {
        pool.meta(&self.pointer(pool, block)?.ok_or_else(|| damaged("a part of a ZFS object is missing"))?)
    }

    /// Fills `buf` with the content from `offset`. Holes are zeros.
    pub fn read(&self, pool: &Pool, offset: u64, buf: &mut [u8]) -> Result<(), Fail> {
        let mut done = 0;
        while done < buf.len() {
            let at = offset.checked_add(done as u64).ok_or_else(|| damaged("a file is too long"))?;
            let inside = (at % self.block) as usize;
            let n = (self.block as usize - inside).min(buf.len() - done);
            let target = &mut buf[done..done + n];
            match self.pointer(pool, at / self.block)? {
                None => target.fill(0),
                Some(bp) => {
                    let b = pool.data(&bp)?;
                    target.copy_from_slice(b.data.get(inside..inside + n).ok_or_else(|| damaged("a block of ZFS is too short"))?);
                }
            }
            done += n;
        }
        Ok(())
    }

    /// Gives each block that is not a hole, in rising order: its number and its pointer. `f` stops with an error.
    pub fn blocks(&self, pool: &Pool, f: &mut dyn FnMut(u64, &Bp) -> Result<(), Fail>) -> Result<(), Fail> {
        for (i, bp) in self.pointers.iter().enumerate() {
            let first = if i == 0 { Some(0) } else { (i as u64).checked_shl(self.span(self.levels - 1)) };
            let Some(first) = first.filter(|n| *n <= self.last) else { break };
            self.below(pool, bp, self.levels - 1, first, f)?;
        }
        Ok(())
    }
    fn below(&self, pool: &Pool, bp: &Bp, level: u64, first: u64, f: &mut dyn FnMut(u64, &Bp) -> Result<(), Fail>) -> Result<(), Fail> {
        if bp.hole() {
            return Ok(());
        }
        self.fits(bp, level)?;
        // blocks of pointers count too, so a damaged object ends
        f(first, bp)?;
        if level == 0 {
            return Ok(());
        }
        let b = pool.meta(bp)?;
        let step = 1u64.checked_shl(self.span(level - 1));
        for i in 0..1u64 << self.fan {
            let next = if i == 0 { Some(first) } else { step.and_then(|s| s.checked_mul(i)).and_then(|n| first.checked_add(n)) };
            let Some(next) = next.filter(|n| *n <= self.last) else { break };
            self.below(pool, &Bp::at(&b, i as usize * 128), level - 1, next, f)?;
        }
        Ok(())
    }

    /// Gives each name of a table with its values: (name, bytes of one value, values in big-endian form). False: a part is damaged.
    pub fn names(&self, pool: &Pool, f: &mut dyn FnMut(&[u8], u8, &[u8])) -> Result<bool, Fail> {
        let head = self.meta(pool, 0)?;
        match head.n64(0) {
            // small: one block with entries of 64 bytes
            0x8000_0000_0000_0003 if head.n16(24) == 0 => {
                for at in (64..head.data.len()).step_by(64) {
                    let name = cut(&head.data[at + 14..at + 64]);
                    if !name.is_empty() {
                        f(name, 8, &head.n64(at).to_be_bytes());
                    }
                }
                Ok(true)
            }
            0x8000_0000_0000_0001 if head.n64(8) == 0x2_F52A_B2AB => self.leaves(pool, &head, f),
            _ => Err(damaged("a table of names is wrong")),
        }
    }

    fn leaves(&self, pool: &Pool, head: &Block, f: &mut dyn FnMut(&[u8], u8, &[u8])) -> Result<bool, Fail> {
        let bad = || damaged("a table of names is wrong");
        let (start, blocks, shift) = (head.n64(16), head.n64(24), head.n64(32));
        if !self.block.is_power_of_two() || !(512..=1 << 20).contains(&self.block) || shift > 26 {
            return Err(bad());
        }
        let count = 1usize << shift;
        let words = self.block as usize / 8;
        // the table of the leaves is in the second half of the head, or in blocks of its own
        if if blocks == 0 { count > words / 2 } else { (count as u64).div_ceil(words as u64) > blocks } {
            return Err(bad());
        }
        let (mut seen, mut whole, mut found, mut last) = (HashSet::new(), true, 0usize, 0);
        let mut table = None;
        for i in 0..count {
            let leaf = if blocks == 0 {
                head.n64((words / 2 + i) * 8)
            } else {
                if i % words == 0 {
                    table = start.checked_add((i / words) as u64).and_then(|n| self.meta(pool, n).ok());
                }
                table.as_ref().map_or(0, |t| t.n64(i % words * 8))
            };
            // a leaf has more than one place in the table, one after the other
            if leaf == 0 || leaf != last && !seen.insert(leaf) {
                whole = false;
                continue;
            }
            if std::mem::replace(&mut last, leaf) == leaf {
                continue;
            }
            match self.meta(pool, leaf).ok().and_then(|b| leaf_names(&b, f)) {
                Some(n) => found += n,
                None => whole = false,
            }
            if found > NAMES {
                return Err(Fail::new("too_large", "A folder has too many files to read."));
            }
        }
        Ok(whole && found as u64 == head.n64(72))
    }
}

/// The bytes before the first zero.
pub(super) fn cut(b: &[u8]) -> &[u8] {
    &b[..b.iter().position(|c| *c == 0).unwrap_or(b.len())]
}

/// The names in a leaf of a large table, and their count. None: the leaf is damaged.
fn leaf_names(b: &Block, f: &mut dyn FnMut(&[u8], u8, &[u8])) -> Option<usize> {
    let size = b.data.len();
    if b.n64(0) != 0x8000_0000_0000_0000 || b.n32(24) != 0x2AB_1EAF {
        return None;
    }
    let chunks = 48 + size / 16;
    let count = (size - size / 16) / 24 - 2;
    let array = |mut chunk: u16, mut left: usize| -> Option<Vec<u8>> {
        let mut out = Vec::with_capacity(left);
        while left > 0 {
            let at = chunks + usize::from(chunk) * 24;
            let c = b.data.get(at..at + 24).filter(|c| usize::from(chunk) < count && c[0] == 251)?;
            let n = left.min(21);
            out.extend_from_slice(&c[1..1 + n]);
            left -= n;
            chunk = b.n16(at + 22);
        }
        Some(out)
    };
    let mut n = 0;
    for i in 0..count {
        let at = chunks + i * 24;
        if b.data.get(at) != Some(&252) {
            continue;
        }
        let width = b.data[at + 1];
        let name = array(b.n16(at + 4), usize::from(b.n16(at + 6)))?;
        let length = usize::from(width) * usize::from(b.n16(at + 10));
        let value = if length <= size { array(b.n16(at + 8), length)? } else { return None };
        f(cut(&name), width, &value);
        n += 1;
    }
    (n == usize::from(b.n16(30))).then_some(n)
}

/// A set of objects: the pool itself, or a dataset.
pub(super) struct Objects {
    pub head: Arc<Block>,
    list: Dnode,
}
impl Objects {
    pub fn open(pool: &Pool, bp: &Bp) -> Result<Objects, Fail> {
        let head = pool.meta(bp)?;
        let list = Dnode::at(&head, 0).filter(|d| d.kind == 10 && head.data.len() >= 1024).ok_or_else(|| damaged("the list of objects is wrong"))?;
        Ok(Objects { head, list })
    }
    /// 1: the pool itself, 2: a file system, 3: a volume.
    pub fn kind(&self) -> u64 {
        self.head.n64(704)
    }
    pub fn object(&self, pool: &Pool, number: u64) -> Result<Dnode, Fail> {
        let bad = || damaged("an object of ZFS is wrong");
        let at = number.checked_mul(512).filter(|_| number > 0).ok_or_else(bad)?;
        let b = self.list.meta(pool, at / self.list.block)?;
        Dnode::at(&b, (at % self.list.block) as usize).ok_or_else(bad)
    }
}
