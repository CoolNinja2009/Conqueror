//! The checksums and the compressions of ZFS blocks, and the packed lists of names and values (XDR) of its labels.
use std::collections::HashMap;

use sha2::Digest;

use super::*;

/// The four words of a checksum.
pub(super) type Sum = [u64; 4];

fn words(digest: &[u8], big: bool) -> Sum {
    std::array::from_fn(|i| if big { u64be(digest, i * 8) } else { u64le(digest, i * 8) })
}

/// SHA-256. ZFS keeps its words in the same form on each kind of computer.
pub(super) fn sha256(b: &[u8]) -> Sum {
    words(&sha2::Sha256::digest(b), true)
}

fn sum2(b: &[u8], get: fn([u8; 8]) -> u64) -> Sum {
    let (mut a0, mut a1, mut b0, mut b1) = (0u64, 0u64, 0u64, 0u64);
    for w in b.as_chunks::<16>().0 {
        a0 = a0.wrapping_add(get(std::array::from_fn(|i| w[i])));
        a1 = a1.wrapping_add(get(std::array::from_fn(|i| w[i + 8])));
        b0 = b0.wrapping_add(a0);
        b1 = b1.wrapping_add(a1);
    }
    [a0, a1, b0, b1]
}
pub(super) fn fletcher2(b: &[u8], big: bool) -> Sum {
    if big { sum2(b, u64::from_be_bytes) } else { sum2(b, u64::from_le_bytes) }
}

fn sum4(data: &[u8], get: fn([u8; 4]) -> u32) -> Sum {
    let (mut a, mut b, mut c, mut d) = (0u64, 0u64, 0u64, 0u64);
    for w in data.as_chunks::<4>().0 {
        a = a.wrapping_add(u64::from(get(*w)));
        b = b.wrapping_add(a);
        c = c.wrapping_add(b);
        d = d.wrapping_add(c);
    }
    [a, b, c, d]
}
pub(super) fn fletcher4(b: &[u8], big: bool) -> Sum {
    if big { sum4(b, u32::from_be_bytes) } else { sum4(b, u32::from_le_bytes) }
}

/// The checksum of a block. `big`: a big-endian computer wrote it. None: the block has no checksum, because the user turned it off.
pub(super) fn checksum(method: u64, b: &[u8], big: bool, salt: Option<&[u8; 32]>) -> Result<Option<Sum>, Fail> {
    Ok(Some(match method {
        // off, and the value for data without parity
        2 | 10 => return Ok(None),
        6 => fletcher2(b, big),
        7 => fletcher4(b, big),
        8 => sha256(b),
        11 => words(&sha2::Sha512_256::digest(b), big),
        12 => return Err(Fail::unsupported("Conqueror does not know the checksum of this ZFS block (Skein).")),
        13 => return Err(Fail::unsupported("Conqueror does not know the checksum of this ZFS block (Edon-R).")),
        14 => words(blake3::keyed_hash(salt.ok_or_else(|| damaged("the key of the checksums is not there"))?, b).as_bytes(), big),
        _ => return Err(damaged("a block of ZFS has an unknown checksum")),
    }))
}

/// The content of a block. It is `size` bytes long, or the block is damaged.
pub(super) fn unpack(method: u64, b: &[u8], size: usize) -> Result<Vec<u8>, Fail> {
    let out = match method {
        2 => Some(b.to_vec()),
        3 => lzjb(b, size),
        5..=13 => miniz_oxide::inflate::decompress_to_vec_zlib_with_limit(b, size).ok(),
        14 => zle(b, size),
        15 => (u32be(b, 0) as usize).checked_add(4).and_then(|end| b.get(4..end)).and_then(|b| lz4(b, size)),
        16 => (u32be(b, 0) as usize).checked_add(8).and_then(|end| b.get(8..end)).and_then(|b| {
            // ZFS removes the signature from the frame
            let mut frame = Vec::with_capacity(b.len() + 4);
            frame.extend_from_slice(&[0x28, 0xB5, 0x2F, 0xFD]);
            frame.extend_from_slice(b);
            zstd::bulk::decompress(&frame, size).ok()
        }),
        _ => return Err(Fail::unsupported("Conqueror does not know the compression of this ZFS block.")),
    };
    out.filter(|o| o.len() == size).ok_or_else(|| damaged("a compressed block of ZFS is wrong"))
}

/// Copies `n` bytes from `back` bytes before the end. The ranges can overlap.
fn repeat(out: &mut Vec<u8>, back: usize, n: usize) -> Option<()> {
    let from = out.len().checked_sub(back).filter(|_| back > 0)?;
    if back >= n {
        out.extend_from_within(from..from + n);
    } else {
        for i in from..from + n {
            out.push(out[i]);
        }
    }
    Some(())
}

fn lzjb(b: &[u8], size: usize) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(size);
    let mut at = 0;
    let (mut map, mut bit) = (0u8, 8);
    while out.len() < size {
        if bit == 8 {
            map = *b.get(at)?;
            at += 1;
            bit = 0;
        }
        if map >> bit & 1 != 0 {
            let w = usize::from(u16be(b.get(at..at + 2)?, 0));
            at += 2;
            let n = (w >> 10) + 3;
            let n = n.min(size - out.len());
            repeat(&mut out, w & 0x3ff, n)?;
        } else {
            out.push(*b.get(at)?);
            at += 1;
        }
        bit += 1;
    }
    Some(out)
}

fn zle(b: &[u8], size: usize) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(size);
    let mut at = 0;
    while out.len() < size {
        let n = usize::from(*b.get(at)?) + 1;
        at += 1;
        if n <= 64 {
            out.extend_from_slice(b.get(at..at + n)?);
            at += n;
        } else {
            out.resize(out.len() + n - 64, 0);
        }
    }
    Some(out)
}

fn lz4(b: &[u8], size: usize) -> Option<Vec<u8>> {
    crate::fs::erofs::unpack::lz4(b, size, crate::fs::erofs::unpack::End::Whole)
}

/// A list of names and values.
pub(super) type List = HashMap<String, Value>;
pub(super) enum Value {
    Number(u64),
    Text(String),
    Lists(Vec<List>),
    /// A type that the reader does not use.
    Other,
}

/// Reads a packed list with its 4 bytes of the encoding. None: it is damaged, or not XDR.
pub(super) fn packed_list(b: &[u8]) -> Option<List> {
    if *b.first()? != 1 {
        return None;
    }
    list(b, &mut 4, 0, &mut (1 << 16))
}

fn list(b: &[u8], at: &mut usize, depth: u32, budget: &mut i32) -> Option<List> {
    let mut out = List::new();
    *at += 8;
    if depth > 8 {
        return None;
    }
    loop {
        *budget -= 1;
        let (size, start) = (u32be(b.get(*at..at.checked_add(8)?)?, 0) as usize, *at);
        if size == 0 {
            *at += 8;
            return Some(out);
        }
        let end = start.checked_add(size).filter(|e| *e <= b.len() && size >= 20 && *budget > 0)?;
        let mut p = start + 8;
        let name = text(b, &mut p)?;
        let (kind, count) = (u32be(b, p), u32be(b, p + 4) as usize);
        p += 8;
        let value = match kind {
            8 if p + 8 <= end => Value::Number(u64be(b, p)),
            9 => Value::Text(text(b, &mut p)?),
            19 => Value::Lists(vec![list(b, &mut p, depth + 1, budget)?]),
            20 if count <= size => Value::Lists((0..count).map(|_| list(b, &mut p, depth + 1, budget)).collect::<Option<_>>()?),
            _ => Value::Other,
        };
        out.insert(name, value);
        *at = end;
    }
}

fn text(b: &[u8], at: &mut usize) -> Option<String> {
    let n = u32be(b.get(*at..at.checked_add(4)?)?, 0) as usize;
    let s = b.get(*at + 4..(*at + 4).checked_add(n)?)?;
    *at += 4 + n.next_multiple_of(4);
    Some(String::from_utf8_lossy(s).into_owned())
}

pub(super) trait Look {
    fn number(&self, name: &str) -> Option<u64>;
    fn text(&self, name: &str) -> &str;
    fn lists(&self, name: &str) -> &[List];
}
impl Look for List {
    fn number(&self, name: &str) -> Option<u64> {
        match self.get(name) {
            Some(Value::Number(n)) => Some(*n),
            _ => None,
        }
    }
    fn text(&self, name: &str) -> &str {
        match self.get(name) {
            Some(Value::Text(s)) => s,
            _ => "",
        }
    }
    fn lists(&self, name: &str) -> &[List] {
        match self.get(name) {
            Some(Value::Lists(l)) => l,
            _ => &[],
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn known_streams() {
        // each stream is written by hand from the rules of its format
        assert_eq!(lz4(&[0x35, b'a', b'b', b'c', 3, 0, 0x50, b'h', b'e', b'l', b'l', b'o'], 17).unwrap(), b"abcabcabcabchello");
        assert_eq!(lzjb(&[0b1000, b'a', b'b', b'c', 6 << 2, 3, b'x'], 13).unwrap(), b"abcabcabcabcx");
        assert_eq!(zle(&[1, b'a', b'b', 64 + 2, 0, b'c'], 6).unwrap(), b"ab\0\0\0c");
        assert!(lz4(&[0x35, b'a', b'b', b'c', 4, 0, 0], 30).is_none() && lzjb(&[1, 0, 0], 9).is_none() && zle(&[], 1).is_none());
        // a = 1 + 2, b = 1 + 3, c = 1 + 4, d = 1 + 5
        assert_eq!(fletcher4(&[1, 0, 0, 0, 2, 0, 0, 0], false), [3, 4, 5, 6]);
        assert_eq!(fletcher4(&[0, 0, 0, 1, 0, 0, 0, 2], true), [3, 4, 5, 6]);
        let mut b = [0; 32];
        (b[0], b[8], b[16], b[24]) = (1, 2, 3, 4);
        assert_eq!(fletcher2(&b, false), [4, 6, 5, 8]);
    }
}
