//! The compressed files of macOS (HFS+ and APFS): an attribute `com.apple.decmpfs` tells the method and the size, and
//! the content is in that attribute or in the resource fork, in units of 64 KiB. zlib and stored content only: the
//! methods LZVN and LZFSE are not there, because no reference was there to test a decompression.
use std::io::Read;

use super::*;

const UNIT: u64 = 64 << 10;
/// The longest content in the attribute.
const INLINE: u64 = 16 << 20;
/// The longest compressed unit.
const PACKED: u64 = 2 * UNIT;

#[derive(Debug, Clone)]
pub(crate) struct Packed {
    pub method: u32,
    pub size: u64,
    /// The bytes of the attribute after its header.
    pub data: Vec<u8>,
}

/// The value of the attribute. None: it is not a decmpfs header.
pub(crate) fn parse(attr: &[u8]) -> Option<Packed> {
    if attr.get(..4) != Some(b"fpmc") || attr.len() < 16 {
        return None;
    }
    Some(Packed { method: u32le(attr, 4), size: u64le(attr, 8).min(1 << 62), data: attr[16..].to_vec() })
}

impl Packed {
    /// The content is in the resource fork.
    pub fn in_fork(&self) -> bool {
        matches!(self.method, 4 | 8 | 10 | 12 | 14)
    }

    /// Reads the content. `fork` reads a range of the resource fork.
    pub fn read(&self, fork: &dyn Fn(u64, usize) -> Result<Vec<u8>, Fail>, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if offset >= self.size || buf.is_empty() {
            return Ok(0);
        }
        let n = (self.size - offset).min(buf.len() as u64) as usize;
        let bad = || damaged("compressed content is wrong");
        match self.method {
            1 | 3 | 9 => {
                if self.size > INLINE {
                    return Err(bad());
                }
                let content = self.unit(&self.data, self.size)?;
                buf[..n].copy_from_slice(&content[offset as usize..offset as usize + n]);
            }
            4 | 10 => {
                let mut done = 0;
                while done < n {
                    let at = offset + done as u64;
                    let number = at / UNIT;
                    let (from, length) = self.place(fork, number)?;
                    if length == 0 || length > PACKED {
                        return Err(bad());
                    }
                    let expected = (self.size - number * UNIT).min(UNIT);
                    let content = self.unit(&fork(from, length as usize)?, expected)?;
                    let part = &content[(at % UNIT) as usize..];
                    let take = part.len().min(n - done);
                    buf[done..done + take].copy_from_slice(&part[..take]);
                    done += take;
                }
            }
            _ => return Err(Fail::unsupported("The file uses a compression of macOS (LZVN or LZFSE) that Conqueror cannot read.")),
        }
        Ok(n)
    }

    /// The place and length of one unit in the resource fork.
    fn place(&self, fork: &dyn Fn(u64, usize) -> Result<Vec<u8>, Fail>, number: u64) -> Result<(u64, u64), Fail> {
        let bad = || damaged("the table of compressed content is wrong");
        let at = number.checked_mul(8).filter(|n| *n < 1 << 32).ok_or_else(bad)?;
        if self.method == 4 {
            // the header of a resource fork (big-endian), then the length of the data, the number of units and the table
            let base = u64::from(u32be(&fork(0, 4)?, 0)) + 4;
            if number >= u64::from(u32le(&fork(base, 4)?, 0)) {
                return Err(bad());
            }
            let e = fork(base + 4 + at, 8)?;
            Ok((base + u64::from(u32le(&e, 0)), u64::from(u32le(&e, 4))))
        } else {
            // a table of offsets: the first one is also the length of the table
            let first = u64::from(u32le(&fork(0, 4)?, 0));
            if number + 1 >= first / 4 {
                return Err(bad());
            }
            let e = fork(number * 4, 8)?;
            let (from, to) = (u64::from(u32le(&e, 0)), u64::from(u32le(&e, 4)));
            Ok((from, to.checked_sub(from).ok_or_else(bad)?))
        }
    }

    /// The content of one unit: exactly `expected` bytes.
    fn unit(&self, data: &[u8], expected: u64) -> Result<Vec<u8>, Fail> {
        let bad = || damaged("compressed content is wrong");
        let out = match self.method {
            1 => data.to_vec(),
            // stored content has one mark byte before it
            9 | 10 => data.get(1..).ok_or_else(bad)?.to_vec(),
            // zlib, or stored content after the low bits 1111 of the first byte
            _ if data.first().is_some_and(|b| b & 0x0f == 0x0f) => data[1..].to_vec(),
            _ => {
                let mut out = Vec::new();
                flate2::read::ZlibDecoder::new(data).take(expected + 1).read_to_end(&mut out).map_err(|_| bad())?;
                out
            }
        };
        if out.len() as u64 != expected {
            return Err(bad());
        }
        Ok(out)
    }
}
