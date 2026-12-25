//! The btrees of bcachefs: nodes with their sets of keys, packed keys, and the keys of the journal on top of them.
use std::collections::{BTreeMap, HashMap};
use std::ops::Range;

use super::pack::checksum;
use super::*;

pub const EXTENTS: u8 = 0;
pub const INODES: u8 = 1;
pub const DIRENTS: u8 = 2;
pub const REFLINK: u8 = 7;
pub const SUBVOLUMES: u8 = 8;
pub const SNAPSHOTS: u8 = 9;
/// The trees that this reader uses.
pub const USED: [u8; 6] = [EXTENTS, INODES, DIRENTS, REFLINK, SUBVOLUMES, SNAPSHOTS];

pub const DELETED: u8 = 0;
const BTREE_PTR: u8 = 5;
const BTREE_PTR_V2: u8 = 18;
const BSET_MAGIC: u64 = 0x9013_5c78_b99e_07f5;
/// The highest level of a node.
const LEVELS: u8 = 3;
/// The most leaves that one search goes through.
const LEAVES: u32 = 1 << 22;
/// The most bytes of nodes that stay in memory.
const CACHE: usize = 48 << 20;

/// The place of a key. An extent has the place of its end.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Pos {
    pub inode: u64,
    pub offset: u64,
    pub snapshot: u32,
}
impl Pos {
    pub const MIN: Pos = Pos { inode: 0, offset: 0, snapshot: 0 };
    pub const MAX: Pos = Pos { inode: u64::MAX, offset: u64::MAX, snapshot: u32::MAX };
    pub fn new(inode: u64, offset: u64, snapshot: u32) -> Pos {
        Pos { inode, offset, snapshot }
    }
    fn read(b: &[u8], at: usize) -> Pos {
        Pos { snapshot: u32le(b, at), offset: u64le(b, at + 4), inode: u64le(b, at + 12) }
    }
    fn next(self) -> Option<Pos> {
        if let Some(snapshot) = self.snapshot.checked_add(1) {
            return Some(Pos { snapshot, ..self });
        }
        if let Some(offset) = self.offset.checked_add(1) {
            return Some(Pos { offset, snapshot: 0, ..self });
        }
        Some(Pos { inode: self.inode.checked_add(1)?, offset: 0, snapshot: 0 })
    }
}

/// A key without its value. `value` is a range of the bytes that hold it.
pub struct Key {
    pub pos: Pos,
    pub kind: u8,
    /// The length of an extent in sectors.
    pub size: u32,
    pub value: Range<usize>,
}

/// How a node packs its keys: the words of a key, and the bits and the smallest value of each field.
struct Format {
    words: usize,
    fields: [(u32, u64); 6],
}
impl Format {
    fn read(b: &[u8]) -> Option<Format> {
        let words = usize::from(u8at(b, 0));
        let mut fields = [(0, 0); 6];
        let mut bits = 24;
        // inode, offset, snapshot, size, version high, version low
        for (i, most) in [64, 64, 32, 32, 32, 64].into_iter().enumerate() {
            let (n, first) = (u32::from(u8at(b, 2 + i)), u64le(b, 8 + i * 8));
            if n > most {
                return None;
            }
            fields[i] = (n, first);
            bits += n;
        }
        (u8at(b, 1) == 6 && words == bits.div_ceil(64) as usize).then_some(Format { words, fields })
    }

    /// Reads a packed key. Its fields start at the highest bit of the last word.
    fn unpack(&self, b: &[u8], at: usize) -> Option<(Pos, u32)> {
        let mut left = self.words * 64;
        let mut out = [0u64; 4];
        for (o, (bits, first)) in out.iter_mut().zip(self.fields) {
            let mut v = 0;
            let mut need = bits as usize;
            while need > 0 {
                let word = u64le(b, at + (left - 1) / 64 * 8);
                let here = (left - 1) % 64 + 1;
                let take = need.min(here);
                let part = word >> (here - take) & u64::MAX >> (64 - take);
                v = if take == 64 { part } else { v << take | part };
                left -= take;
                need -= take;
            }
            *o = v.checked_add(first)?;
        }
        Some((Pos::new(out[0], out[1], u32::try_from(out[2]).ok()?), u32::try_from(out[3]).ok()?))
    }
}

/// Reads the key at `at`, and gives the place of the next one. `format` is None in the journal, which has no packed keys.
fn key(b: &[u8], at: usize, end: usize, format: Option<&Format>) -> Option<(Key, usize)> {
    let next = at + usize::from(u8at(b, at)) * 8;
    if next > end {
        return None;
    }
    let (words, pos, size) = match (u8at(b, at + 1) & 0x7f, format) {
        (1, _) => (5, Pos::read(b, at + 20), u32le(b, at + 16)),
        (0, Some(f)) => {
            if at + f.words * 8 > next {
                return None;
            }
            let (pos, size) = f.unpack(b, at)?;
            (f.words, pos, size)
        }
        _ => return None,
    };
    (at + words * 8 <= next).then(|| (Key { pos, kind: u8at(b, at + 2), size, value: at + words * 8..next }, next))
}

/// All keys of a list of the journal or of the superblock.
pub fn keys(b: &[u8]) -> Option<Vec<Key>> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < b.len() {
        let (k, next) = key(b, at, b.len(), None)?;
        out.push(k);
        at = next;
    }
    Some(out)
}

/// The place of a node on the disk, and what the node must have in its head.
#[derive(Clone)]
pub struct Root {
    pub level: u8,
    at: u64,
    seq: Option<u64>,
    /// The written bytes. 0: not known.
    written: usize,
    min: Option<Pos>,
    pub max: Pos,
    /// The range in the key is right, and the one in the node is old.
    moved: bool,
}
impl Root {
    pub fn read(level: u8, k: &Key, v: &[u8], device: u8) -> Option<Root> {
        let v2 = k.kind == BTREE_PTR_V2;
        if !v2 && k.kind != BTREE_PTR {
            return None;
        }
        let at = extent::pointers(v.get(if v2 { 40 } else { 0 }..)?)?.into_iter().find(|p| p.device == device && !p.cached)?.at;
        Some(Root {
            level,
            at,
            seq: v2.then(|| u64le(v, 8)),
            written: if v2 { usize::from(u16le(v, 16)) * 512 } else { 0 },
            min: v2.then(|| Pos::read(v, 20)),
            max: k.pos,
            moved: v2 && u16le(v, 18) & 1 != 0,
        })
    }
}

pub struct Node {
    data: Vec<u8>,
    pub keys: Vec<Key>,
    max: Pos,
}
impl Node {
    pub fn value(&self, k: &Key) -> &[u8] {
        self.data.get(k.value.clone()).unwrap_or(&[])
    }
}

/// A key of the journal that is newer than the trees.
pub struct Fresh {
    pub kind: u8,
    pub size: u32,
    pub value: Vec<u8>,
}
pub type Overlay = BTreeMap<(u8, u8, Pos), Fresh>;

type Loaded = HashMap<(u8, u8, u64, Pos), Option<Arc<Node>>>;

pub struct Trees {
    pub dev: Arc<dyn Dev>,
    pub device: u8,
    pub magic: u64,
    pub node_size: usize,
    /// The smallest write, in bytes.
    pub block: usize,
    pub roots: HashMap<u8, Root>,
    pub journal: Overlay,
    /// The ranges (first, end) of the numbers of the journal whose sets of keys do not count.
    pub ignored: Vec<(u64, u64)>,
    pub cache: Mutex<(Loaded, usize)>,
}

impl Trees {
    /// Reads one node. None: it is damaged.
    fn read(&self, tree: u8, r: &Root) -> Option<Node> {
        let size = if r.written == 0 { self.node_size } else { r.written };
        if size > self.node_size || size < 160 || r.at.checked_add(size as u64)? > self.dev.size() {
            return None;
        }
        let data = read_bytes(&*self.dev, r.at, size).ok()?;
        let flags = u64le(&data, 24);
        let id = (flags & 15) | (flags >> 9 & 0xffff) << 4;
        let seq = u64le(&data, 136);
        if u64le(&data, 16) != self.magic ^ BSET_MAGIC || id != u64::from(tree) || flags >> 4 & 15 != u64::from(r.level) || r.seq.unwrap_or(seq) != seq {
            return None;
        }
        // extents without this flag have an older order
        if r.level == 0 && matches!(tree, EXTENTS | REFLINK) && flags & 1 << 8 == 0 {
            return None;
        }
        let (mut min, max) = (Pos::read(&data, 32), Pos::read(&data, 52));
        if r.moved {
            min = r.min?;
        } else if max != r.max || r.min.is_some_and(|m| m != min) {
            return None;
        }
        let format = Format::read(&data[80..136])?;
        let mut keys: Vec<Key> = Vec::new();
        let mut at = 0;
        while at < size {
            // the first set of keys is after the head of the node, the others after a checksum
            let head = if at == 0 { 136 } else { at + 16 };
            if head + 24 > size || u64le(&data, head) != seq {
                break;
            }
            let (flags, version) = (u32le(&data, head + 16), u16le(&data, head + 20));
            let end = head + 24 + usize::from(u16le(&data, head + 22)) * 8;
            if end > size || flags & 0x30 != 0 || !KNOWN.contains(&version) || flags >> 16 != 0 && (flags >> 16) as usize * 512 != at {
                return None;
            }
            if checksum(flags as u8 & 15, &data[at + 16..end])? != u64le(&data, at) || u64le(&data, at + 8) != 0 {
                return None;
            }
            let number = u64le(&data, head + 8);
            if self.ignored.iter().any(|r| (r.0..r.1).contains(&number)) {
                if at == 0 {
                    return None;
                }
            } else {
                let mut k = head + 24;
                while k < end {
                    let (found, next) = key(&data, k, end, Some(&format))?;
                    if found.pos >= min && found.pos <= r.max {
                        keys.push(found);
                    } else if !r.moved {
                        return None;
                    }
                    k = next;
                }
            }
            at = end.next_multiple_of(self.block);
        }
        if at == 0 || r.written != 0 && at < size {
            return None;
        }
        Some(self.merge(tree, r.level, min, r.max, data, keys))
    }

    /// Puts the keys of the journal on top. Of the keys with one place, the last one counts.
    fn merge(&self, tree: u8, level: u8, min: Pos, max: Pos, mut data: Vec<u8>, mut keys: Vec<Key>) -> Node {
        if min <= max {
            for ((_, _, pos), f) in self.journal.range((tree, level, min)..=(tree, level, max)) {
                let from = data.len();
                data.extend_from_slice(&f.value);
                keys.push(Key { pos: *pos, kind: f.kind, size: f.size, value: from..data.len() });
            }
        }
        keys.sort_by_key(|k| k.pos);
        let mut out: Vec<Key> = Vec::with_capacity(keys.len());
        for k in keys {
            if out.last().is_some_and(|l| l.pos == k.pos) {
                out.pop();
            }
            out.push(k);
        }
        out.retain(|k| k.kind != DELETED);
        Node { data, keys: out, max }
    }

    fn node(&self, tree: u8, r: &Root) -> Option<Arc<Node>> {
        let id = (tree, r.level, r.at, r.max);
        if let Some(n) = self.cache.lock().unwrap_or_else(|p| p.into_inner()).0.get(&id) {
            return n.clone();
        }
        let n = self.read(tree, r).map(Arc::new);
        let mut cache = self.cache.lock().unwrap_or_else(|p| p.into_inner());
        let size = n.as_ref().map_or(64, |n| n.data.len() + n.keys.len() * size_of::<Key>());
        if cache.1 + size > CACHE {
            *cache = Default::default();
        }
        cache.1 += size;
        cache.0.insert(id, n.clone());
        n
    }

    /// The leaf with this place. The error has the last place that is lost.
    fn leaf(&self, tree: u8, pos: Pos) -> Result<Arc<Node>, Pos> {
        let Some(root) = self.roots.get(&tree) else {
            // the tree has no node yet, but the journal can have its keys
            return Ok(Arc::new(self.merge(tree, 0, Pos::MIN, Pos::MAX, Vec::new(), Vec::new())));
        };
        let mut r = root.clone();
        if r.level > LEVELS {
            return Err(Pos::MAX);
        }
        loop {
            let n = self.node(tree, &r).ok_or(r.max)?;
            if r.level == 0 {
                return Ok(n);
            }
            let k = n.keys.get(n.keys.partition_point(|k| k.pos < pos)).ok_or(r.max)?;
            let child = Root::read(r.level - 1, k, n.value(k), self.device).ok_or(k.pos)?;
            if child.min.is_some_and(|m| m > pos) {
                return Err(k.pos);
            }
            r = child;
        }
    }

    /// Gives each key from `from` to `to`, until `f` gives false. False: a part of the tree is damaged. The keys after it still come.
    pub fn scan(&self, tree: u8, from: Pos, to: Pos, f: &mut dyn FnMut(&Key, &[u8]) -> bool) -> bool {
        let mut whole = true;
        let mut pos = from;
        for _ in 0..LEAVES {
            let max = match self.leaf(tree, pos) {
                Ok(n) => {
                    for k in &n.keys[n.keys.partition_point(|k| k.pos < pos)..] {
                        if k.pos > to || !f(k, n.value(k)) {
                            return whole;
                        }
                    }
                    n.max
                }
                Err(max) => {
                    whole = false;
                    max
                }
            };
            match max.max(pos).next() {
                Some(p) if p <= to => pos = p,
                _ => return whole,
            }
        }
        false
    }
}
