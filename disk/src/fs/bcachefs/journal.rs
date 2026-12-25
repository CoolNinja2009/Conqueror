//! The roots of the trees: from the superblock after a clean end, or from the journal, with the keys that are not in the trees yet.
use std::collections::{BTreeMap, HashMap};

use super::btree::{Fresh, Key, Overlay, Pos, Root, USED};
use super::pack::checksum;
use super::*;

const JSET_MAGIC: u64 = 0x2452_35c1_a362_5032;
/// The most bytes of one part of the journal that this reader keeps.
const KEPT: usize = 1 << 28;

/// The parts of an entry: the tree, the level, the type and the data.
fn parts(b: &[u8]) -> Option<Vec<(u8, u8, u8, &[u8])>> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < b.len() {
        let end = at + 8 + usize::from(u16le(b, at)) * 8;
        out.push((u8at(b, at + 2), u8at(b, at + 3), u8at(b, at + 4), b.get(at + 8..end)?));
        at = end;
    }
    Some(out)
}

#[derive(Default)]
pub struct State {
    pub roots: HashMap<u8, Root>,
    pub fresh: Overlay,
    pub ignored: Vec<(u64, u64)>,
}

impl State {
    /// Takes the roots, the keys and the ranges without value from the parts of one entry. The later entry wins.
    fn take(&mut self, b: &[u8], device: u8) -> Option<()> {
        for (tree, level, kind, data) in parts(b)? {
            match kind {
                0 | 11 if USED.contains(&tree) => {
                    for k in btree::keys(data)? {
                        let Key { pos, kind, size, value } = k;
                        self.fresh.insert((tree, level, pos), Fresh { kind, size, value: data[value].to_vec() });
                    }
                }
                1 if USED.contains(&tree) => {
                    let list = btree::keys(data)?;
                    // a root has all places. A smaller range would make a search go in very small steps
                    let k = list.first().filter(|k| k.pos == Pos::MAX)?;
                    self.roots.insert(tree, Root::read(level, k, &data[k.value.clone()], device)?);
                }
                3 => self.ignored.push((u64le(data, 0), u64le(data, 0).saturating_add(1))),
                4 => self.ignored.push((u64le(data, 0), u64le(data, 8).saturating_add(1))),
                // the owner took the volume back to an older state
                15 => return None,
                _ => {}
            }
        }
        Some(())
    }
    fn skips(&self, seq: u64) -> bool {
        self.ignored.iter().any(|r| (r.0..r.1).contains(&seq))
    }
}

/// The state after a clean end. `clean` is the content of that field of the superblock.
pub fn clean(field: &[u8], ignored: Vec<(u64, u64)>, device: u8) -> Option<State> {
    let mut s = State { ignored, ..Default::default() };
    s.take(field.get(24..)?, device)?;
    Some(s)
}

struct Entry {
    good: bool,
    /// The entry was not the end of a safe write.
    loose: bool,
    last: u64,
    data: Vec<u8>,
}

pub struct Place<'a> {
    pub dev: &'a dyn Dev,
    pub device: u8,
    /// The first 8 bytes of the internal number of the volume.
    pub id: u64,
    pub block: usize,
    /// The bytes of a bucket.
    pub bucket: usize,
    pub buckets: &'a [u64],
}

/// The state after a crash: all entries that the last safe entry still needs.
pub fn replay(p: &Place, ignored: Vec<(u64, u64)>) -> Result<State, Fail> {
    let bad = |what: &str| Fail::new("damaged", format!("Conqueror cannot read the journal of this bcachefs volume: {what}. Mount the volume one time on Linux, then try again."));
    let mut s = State { ignored, ..Default::default() };
    let at = |b: u64| b.checked_mul(p.bucket as u64).filter(|a| a.checked_add(p.bucket as u64).is_some_and(|e| e <= p.dev.size()));
    // the first entry of each bucket tells the order
    let mut order = Vec::new();
    for b in p.buckets {
        let at = at(*b).ok_or_else(|| bad("a part is past the end of the disk"))?;
        let head = read_bytes(p.dev, at, p.block)?;
        if u64le(&head, 16) == p.id ^ JSET_MAGIC {
            order.push((u64le(&head, 24), at));
        } else if head.iter().any(|b| *b != 0) {
            // the start can be damaged, and newer entries can come after it
            order.push((u64::MAX, at));
        }
    }
    order.sort_unstable();
    let mut all: BTreeMap<u64, Entry> = BTreeMap::new();
    let mut kept = 0;
    let mut end = None;
    for (first, at) in order.iter().rev() {
        let b = read_bytes(p.dev, *at, p.bucket)?;
        let mut from = 0;
        while from + 56 <= b.len() {
            let head = &b[from..];
            let (seq, flags) = (u64le(head, 24), u32le(head, 36));
            let size = 56 + u32le(head, 40) as usize * 8;
            // the entries after a damaged one still count: without them, an old state would look like the last one
            if u64le(head, 16) != p.id ^ JSET_MAGIC {
                from += p.block;
                continue;
            }
            let known = size <= head.len() && KNOWN_JOURNAL.contains(&u32le(head, 32)) && flags & 0x10 == 0;
            let good = known && checksum(flags as u8 & 15, &head[16..size]) == Some(u64le(head, 0)) && u64le(head, 8) == 0;
            if !s.skips(seq) && all.get(&seq).is_none_or(|e| !e.good) {
                let data = if good { needed(&head[56..size]).ok_or_else(|| bad("an entry is wrong"))? } else { Vec::new() };
                kept += data.len();
                if kept > KEPT {
                    return Err(Fail::unsupported("The journal of this bcachefs volume is too large to read. Mount the volume one time on Linux, then try again."));
                }
                all.insert(seq, Entry { good, loose: flags & 0x20 != 0, last: u64le(head, 48), data });
            }
            from += if good { size.next_multiple_of(p.block) } else { p.block };
        }
        end = newest(&all);
        if end.is_some_and(|(_, last)| *first <= last) {
            break;
        }
    }
    let (newest, last) = end.ok_or_else(|| bad("it has no entry that is complete"))?;
    if last == 0 || last > newest {
        return Err(bad("an entry is wrong"));
    }
    let window: Vec<(&u64, &Entry)> = all.range(last..=newest).collect();
    // no entry between the first and the last one is allowed to miss
    let mut next = last;
    for (seq, e) in &window {
        next = skip(&s.ignored, next);
        if **seq != next || !e.good {
            return Err(bad("an entry is damaged or missing"));
        }
        next += 1;
    }
    for (_, e) in &window {
        s.take(&e.data, p.device).ok_or_else(|| bad("an entry is wrong"))?;
    }
    // what the trees got after the last safe entry does not count
    s.ignored.push((newest + 1, u64::MAX));
    Ok(s)
}

/// The next number that is not in a range without value.
fn skip(ranges: &[(u64, u64)], mut seq: u64) -> u64 {
    while let Some(r) = ranges.iter().find(|r| (r.0..r.1).contains(&seq)) {
        seq = r.1;
    }
    seq
}

/// The last safe entry, and the first entry that it needs. One entry at the end can be half-written.
fn newest(all: &BTreeMap<u64, Entry>) -> Option<(u64, u64)> {
    let mut torn = false;
    for (seq, e) in all.iter().rev() {
        if e.good && !e.loose {
            return Some((*seq, e.last));
        }
        if !e.good && !e.loose {
            if torn {
                return None;
            }
            torn = true;
        }
    }
    None
}

/// The parts of an entry that `State::take` uses. The other parts are most of the bytes.
fn needed(b: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    let mut at = 0;
    for (tree, _, kind, data) in parts(b)? {
        let end = at + 8 + data.len();
        if matches!(kind, 3 | 4 | 15) || matches!(kind, 0 | 1 | 11) && USED.contains(&tree) {
            out.extend_from_slice(&b[at..end]);
        }
        at = end;
    }
    Some(out)
}
