//! `logical`: a primary partition of an MBR disk becomes a logical one, or a logical one becomes a primary one. The partition stays at its
//! place, and no byte of a partition changes.
//!
//! Each logical partition has one sector of the chain (its EBR) in the space before it. All links of the chain start at the first of these
//! sectors, so a change of one can change them all. The operation never writes to a sector of the old chain: it puts each changed one into a
//! free sector near it. Then sector 0 names the new chain. So one write of one sector is the change, and the old or the new table is complete
//! at each moment. The old sector 0 alone brings the old table back.
use std::sync::Arc;

use serde_json::Value;

use super::change::{merge, no, overlap, understood, Made, Out1, Put, Stage, Stop};
use super::{plan, tables};
use crate::dev::{read_bytes, Dev};
use crate::job::Fail;
use crate::recover::patch::Patch;
use crate::table::{self, MbrEntry, Style};

/// How many sectors of a gap the search for a free one looks at.
const LOOK: usize = 256;

pub fn parse(v: &Value) -> Result<bool, Fail> {
    match v.as_str() {
        Some("logical") => Ok(true),
        Some("primary") => Ok(false),
        _ => Err(Fail::protocol("`to` is not logical or primary.")),
    }
}

/// A logical partition of the new table, in sectors.
#[derive(Clone)]
struct Item {
    first: u64,
    count: u64,
    kind: u8,
    /// Its sector of the old chain.
    old: Option<(u64, Vec<u8>)>,
}
impl Item {
    fn end(&self) -> u64 {
        self.first + self.count
    }
}

/// One sector of the new chain, and its bytes when they are new.
type Links = Vec<(u64, Option<Vec<u8>>)>;

struct Space<'a> {
    dev: &'a dyn Dev,
    sector: u64,
    /// All partitions as (first, end).
    parts: Vec<(u64, u64)>,
    /// The sectors of the old chain.
    chain: Vec<u64>,
}
impl Space<'_> {
    /// The first sector of the space before the partition that starts at `first`.
    fn gap(&self, first: u64) -> u64 {
        self.parts.iter().map(|p| p.1).filter(|e| *e <= first).max().unwrap_or(1)
    }
    /// A free sector before the partition that starts at `first`: near the old one of the chain, or directly before the partition. An empty
    /// one is better: the others can have the end of a deleted partition.
    fn free(&self, first: u64, near: Option<u64>) -> Option<u64> {
        let from = self.gap(first);
        let near = near.filter(|n| (from..first).contains(n));
        let up = near.map_or(first..first, |n| n + 1..first);
        let down = (from..near.unwrap_or(first)).rev();
        let list: Vec<u64> = up.chain(down).filter(|s| !self.chain.contains(s)).take(LOOK).collect();
        let (low, high) = (*list.iter().min()?, *list.iter().max()?);
        let size = self.sector as usize;
        // one read, and one for each sector only when it fails: a sector that nobody can read is not empty
        let all = read_bytes(self.dev, low * self.sector, (high - low + 1) as usize * size).ok();
        let empty = list.iter().find(|s| match &all {
            Some(b) => unused(&b[(**s - low) as usize * size..][..size]),
            None => read_bytes(self.dev, **s * self.sector, size).is_ok_and(|b| unused(&b)),
        });
        // the space behind the MBR can have a boot loader
        empty.or(list.first().filter(|_| from > 1)).copied()
    }

    /// The chain with its first sector at `head`, in an extended partition that ends at `limit`. None: a sector has no free place, or `head` is the old one and its bytes change.
    fn links(&self, items: &[Item], head: u64, limit: u64) -> Result<Option<Links>, Stop> {
        let mut out = Vec::new();
        // the next sector of the chain, and the end of its partition
        let mut next: Option<(u64, u64)> = None;
        for (i, p) in items.iter().enumerate().rev() {
            // the chain of another program can go back, or have more than one sector in one space
            let near = self.gap(p.first)..p.first;
            let same = p.old.as_ref().filter(|(at, _)| near.contains(at)).filter(|(at, b)| {
                let l = MbrEntry::read(&b[462..478]);
                let has = Some(head + u64::from(l.first_lba)).filter(|_| l.extended() && l.first_lba != 0);
                // the link of another program can be longer than the partition behind it, but not than the extended one
                let long = next.is_none_or(|(n, end)| (end..=limit).contains(&(n + u64::from(l.sectors))));
                has == next.map(|n| n.0) && long && (i > 0 || *at == head)
            });
            let (at, bytes) = match same {
                Some((at, _)) => (*at, None),
                None => {
                    let at = if i == 0 { Some(head) } else { self.free(p.first, p.old.as_ref().map(|o| o.0)) };
                    let Some(at) = at.filter(|a| !self.chain.contains(a)) else { return Ok(None) };
                    // the code of an old sector stays
                    let mut b = p.old.as_ref().map_or_else(|| vec![0; self.sector as usize], |o| o.1.clone());
                    b[446..510].fill(0);
                    entry(&mut b, 0, 0, p.kind, at, p.first, p.count);
                    if let Some((n, end)) = next {
                        entry(&mut b, 1, 0, 0x05, head, n, end - n);
                    }
                    b[510..512].copy_from_slice(&[0x55, 0xAA]);
                    (at, Some(b))
                }
            };
            next = Some((at, p.end()));
            out.push((at, bytes));
        }
        out.reverse();
        Ok(Some(out))
    }
}

/// A sector with zeros, or one that an earlier change left: a sector of a chain has zeros in front of its entries, and a boot loader has not.
fn unused(b: &[u8]) -> bool {
    let zero = |r: std::ops::Range<usize>| crate::image::is_zero(&b[r]);
    zero(0..446) && zero(478..510) && zero(512..b.len()) && (zero(446..512) || b[510..512] == [0x55, 0xAA])
}

/// Writes entry `i` (from 0). `base`: the sector that its first sector counts from.
fn entry(b: &mut [u8], i: usize, boot: u8, kind: u8, base: u64, first: u64, count: u64) {
    let at = 446 + i * 16;
    b[at] = boot;
    b[at + 1..at + 4].copy_from_slice(&tables::chs(first));
    b[at + 4] = kind;
    b[at + 5..at + 8].copy_from_slice(&tables::chs(first + count - 1));
    b[at + 8..at + 12].copy_from_slice(&((first - base) as u32).to_le_bytes());
    b[at + 12..at + 16].copy_from_slice(&(count as u32).to_le_bytes());
}

const REPAIR: &str = "Repair the table first.";

pub fn make(disk: &Arc<dyn Dev>, number: u32, start: Option<u64>, logical: bool) -> Result<Made, Stop> {
    let dev = &**disk;
    let sector = u64::from(dev.sector());
    let t = understood(dev)?;
    let Some(m) = t.mbr.as_ref().filter(|_| t.style == Style::Mbr) else {
        return no("style", "A GPT disk has no logical partitions.", "");
    };
    if m.entries.iter().any(MbrEntry::odd) {
        return no("table", "An entry of the partition table has no length, so nobody can tell where its partition is.", REPAIR);
    }
    let extended = m.entries.iter().enumerate().find(|(_, e)| e.used() && e.extended()).map(|(i, e)| (i, *e, u64::from(e.first_lba), u64::from(e.first_lba) + u64::from(e.sectors)));
    let chain = extended.map(|x| table::chain(dev, x.1)).unwrap_or_default();
    let on_a_partition = |s: &u64| t.partitions(dev).iter().any(|p| overlap((s * sector, sector), (p.start, p.length)));
    let outside = |s: &u64| extended.is_none_or(|x| *s < x.2 || *s >= x.3);
    if chain.damaged || chain.sectors.iter().any(|s| on_a_partition(s) || outside(s)) {
        return no("table", "The table of the logical partitions is damaged, or another program made it.", REPAIR);
    }
    let parts = t.partitions(dev);
    let found = parts.iter().find(|p| if let Some(s) = start { p.start == s } else { p.n == number });
    let Some(p) = found.filter(|p| (p.n < 5) == logical) else {
        let what = if logical { "primary" } else { "logical" };
        return no("number", start.map_or(format!("Partition {number} is not a {what} partition."), |s| format!("No {what} partition starts at {s}.")), "");
    };
    let (n, first, count, kind) = (p.n, p.start / sector, p.length / sector, p.mbr_type.unwrap_or_default());
    if matches!(kind, 0x15 | 0x1F | 0x91 | 0x9B) {
        return no("type", "This is a hidden extended partition. It has its own logical partitions.", "");
    }
    let pick = Item { first, count, kind, old: None };

    let mut items = Vec::new();
    for l in &chain.logical {
        items.push(Item { first: l.first_lba, count: u64::from(l.entry.sectors), kind: l.entry.kind, old: Some((l.ebr_lba, read_bytes(dev, l.ebr_lba * sector, sector as usize)?)) });
    }
    items.sort_by_key(|i| i.first);
    // the primary partitions that stay
    let others: Vec<(u64, u64)> = m.entries.iter().enumerate().filter(|(i, e)| e.used() && !e.extended() && *i as u32 + 1 != n).map(|(_, e)| (u64::from(e.first_lba), u64::from(e.sectors))).collect();

    // the new extended partition, without its start: that is the first sector of the chain
    let end = if logical {
        if m.entries[n as usize - 1].boot != 0 {
            return no("active", "A system can start from the active partition only when it is a primary one.", "Turn off its active flag first.");
        }
        let from = extended.map_or(first, |x| x.2.min(first));
        let end = extended.map_or(pick.end(), |x| x.3.max(pick.end()));
        if others.iter().any(|o| overlap(*o, (from, end - from))) {
            return no("extended", "A primary partition is between this one and the extended partition, and a disk can have only one extended partition.", "Choose the partition next to the extended one.");
        }
        items.push(pick.clone());
        items.sort_by_key(|i| i.first);
        end
    } else {
        let at = items.iter().position(|i| i.first == first).unwrap_or(0);
        if at > 0 && at + 1 < items.len() {
            return no("extended", "The partition is between two other logical ones, and a disk can have only one extended partition.", "Choose the first or the last logical partition.");
        }
        items.remove(at);
        if at == 0 { extended.map_or(0, |x| x.3) } else { first }
    };

    let mut zero = read_bytes(dev, 0, sector as usize)?;
    let mut clear = |i: usize| zero[446 + i * 16..462 + i * 16].fill(0);
    // the entry of the extended partition, and the one that the partition gets
    let (outer, own) = if logical {
        clear(n as usize - 1);
        (Some(extended.map_or(n as usize - 1, |x| x.0)), None)
    } else {
        let slot = extended.map_or(0, |x| x.0);
        if items.is_empty() {
            (None, Some(slot))
        } else {
            let Some(free) = m.entries.iter().position(|e| !e.used()) else {
                return no("full", "The disk has no free entry for a primary partition.", "Remove a partition, or make another primary one logical.");
            };
            (Some(slot), Some(free))
        }
    };
    if let Some(i) = own {
        clear(i);
        entry(&mut zero, i, 0, kind, 0, first, count);
    }
    let mut links: Links = Vec::new();
    if let (Some(slot), Some(head)) = (outer, items.first()) {
        let space = Space { dev, sector, parts: parts.iter().map(|p| (p.start / sector, (p.start + p.length).div_ceil(sector))).collect(), chain: chain.sectors.clone() };
        let old = head.old.as_ref().map(|o| o.0);
        let mut found = match old {
            Some(at) => space.links(&items, at, end)?,
            None => None,
        };
        if found.is_none() {
            if let Some(at) = space.free(head.first, old) {
                found = space.links(&items, at, end)?;
            }
        }
        let Some(list) = found else {
            return no("place", "A logical partition needs a free sector before it, and there is none.", "Move the partition by 1 MiB first.");
        };
        let from = list[0].0;
        if end - from > u64::from(u32::MAX) {
            return no("size", "The extended partition would be larger than an MBR disk can have.", "");
        }
        let (kind, boot) = extended.map_or((0x0F, 0), |x| (x.1.kind, x.1.boot));
        entry(&mut zero, slot, boot, kind, 0, from, end - from);
        links = list;
    }

    let mut made = Made::default();
    let puts: Vec<Put> = links.iter().filter_map(|(at, b)| Some(Put::new(at * sector, b.clone()?))).collect();
    if !puts.is_empty() {
        made.stages.push(Stage::of(puts));
    }
    made.stages.push(Stage::of(vec![Put::new(0, zero.clone())]));
    // each place that no partition has
    let mut at = 0;
    for (from, len) in merge(parts.iter().map(|p| (p.start, p.length)).collect()).into_iter().chain([(dev.size() / sector * sector, 0)]) {
        made.zone.push((at, from - at));
        at = from + len;
    }

    // read the new table as another program does, before anything is on the disk
    let patches = links.iter().filter_map(|(at, b)| Some((at * sector, b.clone()?))).chain([(0, zero)]).collect();
    let new = Patch::new(disk.clone(), patches);
    let after = table::read(&new);
    let places = |t: &table::Table, dev: &dyn Dev| {
        let mut v: Vec<_> = t.partitions(dev).iter().map(|p| (p.start, p.length, p.mbr_type)).collect();
        v.sort_unstable();
        v
    };
    let number = after.partitions(&new).iter().find(|q| q.start == p.start).map_or(0, |q| q.n);
    if plan::not_understood(&new, &after).is_some() || places(&after, &new) != places(&t, dev) || (number >= 5) != logical {
        return Err(Fail::new("engine", "The new table would not be correct.").into());
    }

    let more = parts.iter().filter(|q| q.n >= 5 && q.start != p.start).any(|q| after.partitions(&new).iter().any(|r| r.start == q.start && r.n != q.n));
    let tail = if more { " Other logical partitions get new numbers too." } else { "" };
    made.notes.push(("boot", format!("Partition {n} becomes partition {number}.{tail} A system that finds its partitions by their numbers may not start.")));
    made.parts.push(Out1 { number, start: p.start, length: p.length, ..Default::default() });
    made.steps = vec![("table", number, p.start, p.length), ("check", 0, 0, 0)];
    made.locks = parts.iter().filter(|q| q.n >= 5 || q.n == n).map(|q| (q.start, q.length)).collect();
    Ok(made)
}
