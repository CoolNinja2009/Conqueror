//! Checksums, compression and the packed numbers of bcachefs.
use super::*;

const fn table32() -> [u32; 256] {
    let mut t = [0; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut n = 0;
        while n < 8 {
            c = if c & 1 != 0 { c >> 1 ^ 0x82f6_3b78 } else { c >> 1 };
            n += 1;
        }
        t[i] = c;
        i += 1;
    }
    t
}
/// The polynomial of ECMA-182, highest bit first.
const fn table64() -> [u64; 256] {
    let mut t = [0; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = (i as u64) << 56;
        let mut n = 0;
        while n < 8 {
            c = if c >> 63 != 0 { c << 1 ^ 0x42f0_e1eb_a9ea_3693 } else { c << 1 };
            n += 1;
        }
        t[i] = c;
        i += 1;
    }
    t
}
static CRC32C: [u32; 256] = table32();
static CRC64: [u64; 256] = table64();

fn crc32c(seed: u32, data: &[u8]) -> u32 {
    data.iter().fold(seed, |c, b| CRC32C[((c ^ u32::from(*b)) & 0xff) as usize] ^ c >> 8)
}
fn crc64(seed: u64, data: &[u8]) -> u64 {
    data.iter().fold(seed, |c, b| CRC64[((c >> 56) as u8 ^ b) as usize] ^ c << 8)
}

pub const SUM_NONE: u8 = 0;

/// The checksum of a type. None: encryption, or a type that this reader does not know.
pub fn checksum(kind: u8, data: &[u8]) -> Option<u64> {
    Some(match kind {
        SUM_NONE => 0,
        1 => u64::from(!crc32c(!0, data)),
        2 => !crc64(!0, data),
        5 => u64::from(crc32c(0, data)),
        6 => crc64(0, data),
        7 => xxhash_rust::xxh64::xxh64(data, 0),
        _ => return None,
    })
}

/// The number at the start of `b`, and its length. The ones at the low end of the first byte give the length.
pub fn varint(b: &[u8]) -> Option<(u64, usize)> {
    let len = b.first()?.trailing_ones() as usize + 1;
    let b = b.get(..len)?;
    if len == 9 {
        return Some((u64le(b, 1), len));
    }
    let mut w = [0; 8];
    w[..len].copy_from_slice(b);
    Some((u64::from_le_bytes(w) >> len, len))
}

/// A field of the first inodes: big-endian, and the highest set bit of the first byte gives the length.
pub fn old_field(b: &[u8]) -> Option<(u128, usize)> {
    let zeros = b.first()?.leading_zeros() as usize;
    let len = *[1, 2, 3, 4, 6, 8, 10, 13].get(zeros)?;
    let v = b.get(..len)?.iter().fold(0u128, |v, b| v << 8 | u128::from(*b));
    Some((v ^ 1u128 << (len * 8 - 1 - zeros), len))
}

/// One block of LZ4. The block can have bytes after its end, so the end is where `size` bytes are there.
fn lz4(b: &[u8], size: usize) -> Option<Vec<u8>> {
    crate::fs::erofs::unpack::lz4(b, size, crate::fs::erofs::unpack::End::Prefix)
}

/// The content of a compressed extent, which has exactly `size` bytes.
pub fn unpack(method: u8, data: &[u8], size: usize) -> Option<Vec<u8>> {
    let out = match method {
        1 | 3 => lz4(data, size)?,
        2 => {
            // a raw stream without the head of zlib
            let mut out = vec![0; size];
            let mut d = flate2::Decompress::new(false);
            let end = d.decompress(data, &mut out, flate2::FlushDecompress::Finish).ok()?;
            if end != flate2::Status::StreamEnd {
                return None;
            }
            out.truncate(d.total_out() as usize);
            out
        }
        4 => {
            let len = u32le(data, 0) as usize;
            zstd::bulk::decompress(data.get(4..len.checked_add(4)?)?, size).ok()?
        }
        _ => return None,
    };
    (out.len() == size).then_some(out)
}
