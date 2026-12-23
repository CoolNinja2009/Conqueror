//! The cut of a stream into blocks at places that its bytes choose, so a new byte at the start of a file changes only the blocks near it.
//! The method is FastCDC (Xia and others, 2016) with a gear hash and two masks.

pub struct Sizes {
    /// No cut before this length.
    pub least: usize,
    /// The usual length is 2 to the power of this.
    pub bits: u32,
    pub most: usize,
}
/// Files.
pub const DATA: Sizes = Sizes { least: 512 << 10, bits: 20, most: 4 << 20 };
/// Lists of folders. A small block keeps the cost of one new file in a large folder low.
pub const TREE: Sizes = Sizes { least: 16 << 10, bits: 16, most: 256 << 10 };

/// The length of the first block of `data`. `data` has at least `most` bytes, or all bytes to the end of the stream. 0 only for no bytes.
pub fn cut(gear: &[u64; 256], s: &Sizes, data: &[u8]) -> usize {
    if data.len() <= s.least {
        return data.len();
    }
    // the high bits: they depend on the last 64 bytes
    let mask = |bits: u32| !0u64 << (64 - bits);
    // first a cut is rare, after the usual length it is likely: the lengths come near to the usual one
    let (rare, likely) = (mask(s.bits + 1), mask(s.bits - 1));
    let end = data.len().min(s.most);
    let usual = end.min(1 << s.bits).max(s.least);
    let mut h = 0u64;
    for (part, from, mask) in [(&data[s.least..usual], s.least, rare), (&data[usual..end], usual, likely)] {
        for (i, b) in part.iter().enumerate() {
            h = (h << 1).wrapping_add(gear[usize::from(*b)]);
            if h & mask == 0 {
                return from + i + 1;
            }
        }
    }
    end
}

#[cfg(test)]
mod tests {
    use super::*;

    fn gear() -> [u64; 256] {
        std::array::from_fn(|i| u64::from_le_bytes(blake3::hash(&[i as u8]).as_bytes()[..8].try_into().unwrap()))
    }
    fn data(seed: u8, n: usize) -> Vec<u8> {
        let mut v = vec![0; n];
        blake3::Hasher::new().update(&[seed]).finalize_xof().fill(&mut v);
        v
    }
    fn blocks(g: &[u64; 256], s: &Sizes, mut d: &[u8]) -> Vec<Vec<u8>> {
        let mut out = Vec::new();
        while !d.is_empty() {
            let n = cut(g, s, &d[..d.len().min(s.most)]);
            out.push(d[..n].to_vec());
            d = &d[n..];
        }
        out
    }

    #[test]
    fn a_change_moves_few_blocks() {
        let g = gear();
        for s in [&DATA, &TREE] {
            let d = data(1, s.most * 12);
            let a = blocks(&g, s, &d);
            assert_eq!(a.concat(), d);
            assert!(a[..a.len() - 1].iter().all(|b| (s.least..=s.most).contains(&b.len())));
            let mean = d.len() / a.len();
            assert!((1 << (s.bits - 1)..1 << (s.bits + 1)).contains(&mean), "{mean}");
            let mut x = d.clone();
            x.splice(100..100, *b"new bytes");
            let b = blocks(&g, s, &x);
            let fresh = b.iter().filter(|b| !a.contains(b)).count();
            assert!(fresh <= 2, "{fresh} of {}", b.len());
        }
        assert_eq!(cut(&g, &DATA, &[]), 0);
        // equal bytes have no place for a cut
        assert_eq!(cut(&g, &DATA, &vec![0; DATA.most]), DATA.most);
    }
}
