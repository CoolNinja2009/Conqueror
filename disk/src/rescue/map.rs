//! The map of a rescue: the state of each byte of the source, in the text format of the map file of GNU ddrescue. So the
//! map of one program works with the other. The code is our own, from the description of the format.
//!
//! The map covers the source with no gap. Two areas next to each other with the same state are one area.
use std::collections::BTreeMap;

/// Not tried.
pub const UNTRIED: u8 = b'?';
/// A block with a read error. Its edges are not trimmed.
pub const UNTRIMMED: u8 = b'*';
/// A trimmed block that is not read sector by sector.
pub const UNSCRAPED: u8 = b'/';
/// A bad sector.
pub const BAD: u8 = b'-';
/// Read, and in the image.
pub const DONE: u8 = b'+';

/// The states, the worst one first.
pub const STATES: [u8; 5] = [BAD, UNSCRAPED, UNTRIMMED, UNTRIED, DONE];

/// The longest map file that a read accepts.
pub const MOST_TEXT: u64 = 64 << 20;

fn slot(s: u8) -> usize {
    STATES.iter().position(|x| *x == s).unwrap_or(3)
}

/// A list of ranges (start, end): sorted, with no overlap.
pub type Ranges = Vec<(u64, u64)>;

#[derive(Debug, Clone)]
pub struct Map {
    /// The start of each area and its state. An area ends where the next one starts, or at `size`.
    areas: BTreeMap<u64, u8>,
    size: u64,
    /// The bytes of each state, in the order of `STATES`.
    bytes: [u64; 5],
}

/// Where the last run was.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Place {
    pub pos: u64,
    /// `?` copy, `*` trim, `/` scrape, `-` retry, `+` finished.
    pub status: u8,
    pub pass: u32,
    /// The group of areas of the run (files, used, rest). Our own comment line: ddrescue does not read it.
    pub tier: u32,
}
impl Default for Place {
    fn default() -> Place {
        Place { pos: 0, status: UNTRIED, pass: 1, tier: 0 }
    }
}

impl Map {
    pub fn new(size: u64) -> Map {
        let mut bytes = [0; 5];
        bytes[slot(UNTRIED)] = size;
        let areas = if size > 0 { BTreeMap::from([(0, UNTRIED)]) } else { BTreeMap::new() };
        Map { areas, size, bytes }
    }

    pub fn size(&self) -> u64 {
        self.size
    }

    pub fn bytes(&self, state: u8) -> u64 {
        self.bytes[slot(state)]
    }

    /// The area that holds `at`: (start, end, state).
    pub fn area(&self, at: u64) -> Option<(u64, u64, u8)> {
        if at >= self.size {
            return None;
        }
        let (&start, &state) = self.areas.range(..=at).next_back()?;
        let end = self.areas.range(at + 1..).next().map_or(self.size, |a| *a.0);
        Some((start, end, state))
    }

    pub fn areas(&self) -> impl Iterator<Item = (u64, u64, u8)> + '_ {
        let ends = self.areas.keys().skip(1).copied().chain([self.size]);
        self.areas.iter().zip(ends).map(|((&start, &state), end)| (start, end, state))
    }

    /// The areas that have a part in `from..to`, cut to this range.
    pub fn within(&self, from: u64, to: u64) -> Vec<(u64, u64, u8)> {
        let mut out = Vec::new();
        let mut at = from;
        while let Some((_, end, state)) = self.area(at).filter(|_| at < to) {
            out.push((at, end.min(to), state));
            at = end;
        }
        out
    }

    pub fn set(&mut self, from: u64, to: u64, state: u8) {
        let to = to.min(self.size);
        if from >= to {
            return;
        }
        for (a, b, s) in self.within(from, to) {
            self.bytes[slot(s)] -= b - a;
        }
        self.bytes[slot(state)] += to - from;
        // the state after the range stays
        let after = self.area(to).map(|a| a.2);
        let inside: Vec<u64> = self.areas.range(from..=to).map(|a| *a.0).collect();
        for k in inside {
            self.areas.remove(&k);
        }
        if self.areas.range(..from).next_back().is_none_or(|a| *a.1 != state) {
            self.areas.insert(from, state);
        }
        if let Some(after) = after.filter(|a| *a != state) {
            self.areas.insert(to, after);
        }
    }

    /// The first piece with `state` at or after `from`, inside `ranges`.
    pub fn next(&self, state: u8, from: u64, ranges: &[(u64, u64)]) -> Option<(u64, u64)> {
        let first = ranges.partition_point(|r| r.1 <= from);
        for &(a, b) in &ranges[first..] {
            let mut at = a.max(from);
            while at < b {
                let (_, end, s) = self.area(at)?;
                if s == state {
                    return Some((at, end.min(b)));
                }
                at = end;
            }
        }
        None
    }

    /// The last piece with `state` that starts before `before`, inside `ranges`.
    pub fn prev(&self, state: u8, before: u64, ranges: &[(u64, u64)]) -> Option<(u64, u64)> {
        let last = ranges.partition_point(|r| r.0 < before);
        for &(a, b) in ranges[..last].iter().rev() {
            let mut to = b.min(before).min(self.size);
            while to > a {
                let (start, _, s) = self.area(to - 1)?;
                if s == state {
                    return Some((start.max(a), to));
                }
                to = start;
            }
        }
        None
    }

    /// The bytes with `state` inside `ranges`.
    pub fn count(&self, state: u8, ranges: &[(u64, u64)]) -> u64 {
        ranges.iter().flat_map(|r| self.within(r.0, r.1)).filter(|a| a.2 == state).map(|a| a.1 - a.0).sum()
    }

    /// One character for each of `cells` parts of the source: its worst state.
    pub fn cells(&self, cells: u64) -> String {
        let cells = cells.min(self.size);
        let mut worst = vec![slot(DONE); cells as usize];
        let at = |byte: u64| (u128::from(byte) * u128::from(cells) / u128::from(self.size)) as usize;
        for (a, b, s) in self.areas() {
            if s == DONE || cells == 0 {
                continue;
            }
            for c in &mut worst[at(a)..=at(b - 1)] {
                *c = (*c).min(slot(s));
            }
        }
        worst.into_iter().map(|c| char::from(STATES[c])).collect()
    }

    /// The text of the map file.
    pub fn text(&self, place: Place) -> String {
        use std::fmt::Write;
        let mut t = String::from("# Mapfile. Created by Conqueror, in the format of GNU ddrescue\n");
        let _ = writeln!(t, "# cq tier {}", place.tier);
        t.push_str("# current_pos  current_status  current_pass\n");
        let _ = writeln!(t, "0x{:08X}     {}               {}", place.pos, char::from(place.status), place.pass);
        t.push_str("#      pos        size  status\n");
        for (a, b, s) in self.areas() {
            let _ = writeln!(t, "0x{a:08X}  0x{:08X}  {}", b - a, char::from(s));
        }
        t
    }

    /// Reads a map file. `size`: the size of the source; None: the end of the last area. A map that does not reach `size`
    /// has not tried the rest. A boundary inside a sector moves so that a sector is done only when all of it is done.
    pub fn read(text: &str, size: Option<u64>, sector: u64) -> Result<(Map, Place), String> {
        let mut place = Place::default();
        let mut blocks: Vec<(u64, u64, u8)> = Vec::new();
        let mut status_line = false;
        for (n, line) in text.lines().enumerate() {
            let wrong = || format!("line {} is not valid", n + 1);
            let line = line.trim();
            if let Some(comment) = line.strip_prefix('#') {
                if let Some(t) = comment.trim().strip_prefix("cq tier ") {
                    place.tier = t.trim().parse().unwrap_or(0);
                }
                continue;
            }
            let words: Vec<&str> = line.split_whitespace().collect();
            if words.is_empty() {
                continue;
            }
            if !status_line {
                status_line = true;
                if !(2..=3).contains(&words.len()) {
                    return Err(wrong());
                }
                place.pos = number(words[0]).ok_or_else(wrong)?;
                place.status = letter(words[1], b"?*/-+FG").ok_or_else(wrong)?;
                place.pass = match words.get(2) {
                    Some(w) => number(w).and_then(|p| u32::try_from(p).ok()).filter(|p| *p > 0).ok_or_else(wrong)?,
                    None => 1,
                };
                continue;
            }
            if words.len() != 3 {
                return Err(wrong());
            }
            let (pos, len) = (number(words[0]).ok_or_else(wrong)?, number(words[1]).ok_or_else(wrong)?);
            let state = letter(words[2], &STATES).ok_or_else(wrong)?;
            let end = pos.checked_add(len).filter(|_| len > 0).ok_or_else(wrong)?;
            if blocks.last().is_some_and(|b| pos < b.1) {
                return Err(format!("line {} is on top of the line before it", n + 1));
            }
            blocks.push((pos, end, state));
        }
        let Some(last) = blocks.last().map(|b| b.1) else { return Err("the map has no areas".into()) };
        let size = size.unwrap_or(last);
        if last > size {
            return Err("the map is longer than the source".into());
        }
        let sector = sector.max(1);
        let mut map = Map::new(size);
        // the areas that are done, each one in whole sectors
        let mut done: Ranges = Vec::new();
        for &(a, b, s) in &blocks {
            if s != DONE {
                continue;
            }
            match done.last_mut() {
                Some(l) if l.1 == a => l.1 = b,
                _ => done.push((a, b)),
            }
        }
        for &(a, b, s) in &blocks {
            if s != DONE {
                map.set(a / sector * sector, b.div_ceil(sector).saturating_mul(sector), s);
            }
        }
        for (a, b) in done {
            let from = a.div_ceil(sector).saturating_mul(sector);
            let to = if b == size { size } else { b / sector * sector };
            map.set(from, to, DONE);
        }
        place.pos = place.pos.min(size);
        Ok((map, place))
    }
}

/// A number as `strtoull` with base 0 reads it: hexadecimal, octal or decimal.
fn number(word: &str) -> Option<u64> {
    if let Some(h) = word.strip_prefix("0x").or_else(|| word.strip_prefix("0X")) {
        return u64::from_str_radix(h, 16).ok();
    }
    if word.len() > 1 && word.starts_with('0') {
        return u64::from_str_radix(&word[1..], 8).ok();
    }
    word.parse().ok()
}

fn letter(word: &str, allowed: &[u8]) -> Option<u8> {
    match word.as_bytes() {
        [c] if allowed.contains(c) => Some(*c),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn set_keeps_the_map_whole_and_counts_the_bytes() {
        let size = 4096u64;
        let mut map = Map::new(size);
        let mut model = vec![UNTRIED; size as usize];
        let mut seed = 0x1234_5678u64;
        let mut next = |n: u64| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed % n
        };
        for _ in 0..3000 {
            let a = next(size);
            let most = if next(10) == 0 { size } else { 40 };
            let b = a + 1 + next(most);
            let s = STATES[next(5) as usize];
            map.set(a, b, s);
            model[a as usize..(b.min(size)) as usize].fill(s);
            let areas: Vec<_> = map.areas().collect();
            assert_eq!(areas[0].0, 0);
            assert!(areas.windows(2).all(|w| w[0].1 == w[1].0 && w[0].2 != w[1].2), "{areas:?}");
            assert_eq!(areas.last().map(|a| a.1), Some(size));
        }
        for (i, s) in model.iter().enumerate() {
            assert_eq!(map.area(i as u64).map(|a| a.2), Some(*s), "byte {i}");
        }
        for s in STATES {
            assert_eq!(map.bytes(s), model.iter().filter(|x| **x == s).count() as u64);
        }
    }

    #[test]
    fn next_and_prev_stay_inside_the_ranges() {
        let mut map = Map::new(100);
        map.set(10, 20, DONE);
        map.set(50, 60, BAD);
        let ranges = [(0u64, 15u64), (18, 55), (70, 100)];
        assert_eq!(map.next(UNTRIED, 0, &ranges), Some((0, 10)));
        assert_eq!(map.next(UNTRIED, 10, &ranges), Some((20, 50)));
        assert_eq!(map.next(BAD, 0, &ranges), Some((50, 55)));
        assert_eq!(map.next(DONE, 16, &ranges), Some((18, 20)));
        assert_eq!(map.next(UNTRIED, 100, &ranges), None);
        assert_eq!(map.prev(UNTRIED, 100, &ranges), Some((70, 100)));
        assert_eq!(map.prev(UNTRIED, 70, &ranges), Some((20, 50)));
        assert_eq!(map.prev(UNTRIED, 20, &ranges), Some((0, 10)));
        assert_eq!(map.prev(UNTRIED, 0, &ranges), None);
    }

    #[test]
    fn a_boundary_inside_a_sector_makes_the_sector_not_done() {
        let text = "0 ? 1\n0 1000 +\n1000 100 -\n1100 948 +\n";
        let (map, _) = Map::read(text, Some(2048), 512).unwrap();
        let got: Vec<_> = map.areas().collect();
        assert_eq!(got, [(0, 512, DONE), (512, 1536, BAD), (1536, 2048, DONE)]);
    }

    #[test]
    fn the_cells_show_the_worst_state() {
        let mut map = Map::new(100);
        map.set(0, 100, DONE);
        map.set(55, 56, BAD);
        assert_eq!(map.cells(4), "++-+");
        assert_eq!(Map::new(3).cells(10), "???");
    }
}
