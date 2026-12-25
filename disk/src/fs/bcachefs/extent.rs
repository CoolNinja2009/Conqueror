//! The value of an extent: pointers to the disk, each with the checksum and the compression that come before it.

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Pointer {
    /// The byte on the device where the extent starts, as it was written.
    pub at: u64,
    pub device: u8,
    /// A copy that can be old.
    pub cached: bool,
    pub unwritten: bool,
    pub pack: Option<Pack>,
}

/// How an extent was written. The sizes are sectors.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Pack {
    pub stored: u32,
    pub size: u32,
    /// The first sector that is still in use.
    pub skip: u32,
    pub sum: u8,
    pub method: u8,
    pub value: (u64, u64),
}

/// The marks of an extent: its content is known to be damaged.
pub fn poisoned(v: &[u8]) -> bool {
    entries(v).is_some_and(|l| l.iter().any(|(kind, w)| *kind == 6 && w[0] >> 7 & 1 != 0))
}

/// The parts of the value: the kind is the place of the lowest set bit. None: the value has a part that this reader does not know.
fn entries(v: &[u8]) -> Option<Vec<(u32, Vec<u64>)>> {
    let words: Vec<u64> = v.as_chunks::<8>().0.iter().map(|c| u64::from_le_bytes(*c)).collect();
    let mut out = Vec::new();
    let mut at = 0;
    while at < words.len() {
        let kind = words[at].trailing_zeros();
        let len = match kind {
            2 => 2,
            3 => 3,
            // a pointer, a short checksum, a stripe, the options of two versions, marks, a back pointer
            0 | 1 | 4..=8 => 1,
            _ => return None,
        };
        out.push((kind, words.get(at..at + len)?.to_vec()));
        at += len;
    }
    Some(out)
}

pub fn pointers(v: &[u8]) -> Option<Vec<Pointer>> {
    let mut pack = None;
    let mut out = Vec::new();
    for (kind, w) in entries(v)? {
        let bits = |from: u32, count: u32| w[0] >> from & ((1 << count) - 1);
        match kind {
            0 => out.push(Pointer { at: bits(4, 44) * 512, device: bits(48, 8) as u8, cached: bits(1, 1) != 0, unwritten: bits(3, 1) != 0, pack }),
            1..=3 => {
                // the place of the first size, the bits of a size, the place of the types
                let (from, width, types) = [(2, 7, 24), (3, 9, 40), (4, 13, 56)][kind as usize - 1];
                pack = Some(Pack {
                    stored: bits(from, width) as u32 + 1,
                    size: bits(from + width, width) as u32 + 1,
                    skip: bits(from + 2 * width, width) as u32,
                    sum: bits(types, 4) as u8,
                    method: bits(types + 4, 4) as u8,
                    value: match kind {
                        1 => (w[0] >> 32, 0),
                        2 => (w[1], w[0] >> 48),
                        _ => (w[1], w[2]),
                    },
                });
            }
            _ => {}
        }
    }
    Some(out)
}
