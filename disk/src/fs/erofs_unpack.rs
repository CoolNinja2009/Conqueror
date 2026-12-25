//! The decoders of the compressed blocks of EROFS and SquashFS, and a cache of their output.
//! Safe code only: a wrong stream gives None, and no stream gives more bytes than the caller permits.
use std::collections::VecDeque;
use std::io::Read;
use std::sync::{Arc, Mutex};

/// The most memory in KiB that a stream of LZMA or xz can ask for. A block of SquashFS has 1 MiB or less.
const MEMORY: u32 = 16 << 10;

/// How a stream ends.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(crate) enum End {
    /// The stream has at most this number of bytes, and it must be complete.
    Whole,
    /// Only the first bytes of the stream count. The rest is not read.
    Prefix,
}

fn collect(from: impl Read, most: usize, end: End) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(most.min(1 << 20));
    // one byte more shows that the stream is too long
    from.take(most as u64 + u64::from(end == End::Whole)).read_to_end(&mut out).ok()?;
    (out.len() <= most).then_some(out)
}

/// One block of LZ4 without a frame.
pub(crate) fn lz4(data: &[u8], most: usize, end: End) -> Option<Vec<u8>> {
    let mut out: Vec<u8> = Vec::with_capacity(most.min(1 << 20));
    let mut at = 0usize;
    let length = |at: &mut usize, first: u8| -> Option<usize> {
        let mut n = usize::from(first);
        if n == 15 {
            loop {
                let b = *data.get(*at)?;
                *at += 1;
                n += usize::from(b);
                if b != 255 {
                    break;
                }
            }
        }
        Some(n)
    };
    loop {
        let token = *data.get(at)?;
        at += 1;
        let n = length(&mut at, token >> 4)?;
        let room = most - out.len();
        if n >= room && end == End::Prefix {
            out.extend_from_slice(data.get(at..at.checked_add(room)?)?);
            return Some(out);
        }
        if n > room {
            return None;
        }
        out.extend_from_slice(data.get(at..at.checked_add(n)?)?);
        at += n;
        // the last sequence has no match
        if at == data.len() {
            return Some(out);
        }
        let distance = usize::from(u16::from_le_bytes([*data.get(at)?, *data.get(at + 1)?]));
        at += 2;
        let mut n = length(&mut at, token & 15)? + 4;
        if distance == 0 || distance > out.len() {
            return None;
        }
        if n > most - out.len() {
            if end == End::Whole {
                return None;
            }
            n = most - out.len();
        }
        // the source and the target can overlap
        let from = out.len() - distance;
        for i in 0..n {
            out.push(out[from + i]);
        }
        if end == End::Prefix && out.len() == most {
            return Some(out);
        }
    }
}

/// DEFLATE without a header.
pub(crate) fn deflate(data: &[u8], most: usize, end: End) -> Option<Vec<u8>> {
    collect(flate2::read::DeflateDecoder::new(data), most, end)
}

pub(crate) fn zlib(data: &[u8], most: usize) -> Option<Vec<u8>> {
    collect(flate2::read::ZlibDecoder::new(data), most, End::Whole)
}

pub(crate) fn zstd(data: &[u8], most: usize, end: End) -> Option<Vec<u8>> {
    let mut d = zstd::stream::read::Decoder::with_buffer(data).ok()?.single_frame();
    d.window_log_max(24).ok()?;
    collect(d, most, end)
}

/// MicroLZMA: a raw stream of LZMA whose first byte, which is always 0, holds the inverted properties. The stream has exactly
/// `size` bytes, or more with `End::Prefix`.
pub(crate) fn microlzma(data: &[u8], size: usize, end: End) -> Option<Vec<u8>> {
    let (first, rest) = data.split_first()?;
    let raw = std::io::Cursor::new([0u8]).chain(rest);
    let mut d = lzma_rust2::LzmaReader::new_with_props(raw, size as u64, !first, 8 << 20, None).ok()?;
    d.set_relaxed_end_condition(end == End::Prefix);
    collect(d, size, End::Prefix)
}

/// The .lzma format: the properties, the dictionary and the size come first.
pub(crate) fn lzma(data: &[u8], most: usize) -> Option<Vec<u8>> {
    collect(lzma_rust2::LzmaReader::new_mem_limit(data, MEMORY, None).ok()?, most, End::Whole)
}

/// One .xz stream, with the filters for programs (BCJ) that its header names.
pub(crate) fn xz(data: &[u8], most: usize) -> Option<Vec<u8>> {
    collect(lzma_rust2::XzReader::new_mem_limit(data, false, MEMORY), most, End::Whole)
}

type Output<K> = VecDeque<(K, Arc<Vec<u8>>)>;
/// The last unpacked blocks, so small reads do not unpack the same block again.
pub(crate) struct Blocks<K>(Mutex<(Output<K>, usize)>);
const BLOCKS: usize = 128;
const BYTES: usize = 24 << 20;
impl<K: PartialEq> Blocks<K> {
    pub fn new() -> Blocks<K> {
        Blocks(Mutex::new((VecDeque::new(), 0)))
    }
    /// The block of a key. `make` unpacks it when it is not there.
    pub fn get<E>(&self, key: K, make: impl FnOnce() -> Result<Vec<u8>, E>) -> Result<Arc<Vec<u8>>, E> {
        if let Some((_, b)) = self.0.lock().unwrap_or_else(|p| p.into_inner()).0.iter().find(|b| b.0 == key) {
            return Ok(b.clone());
        }
        let made = Arc::new(make()?);
        let mut held = self.0.lock().unwrap_or_else(|p| p.into_inner());
        held.1 += made.len();
        held.0.push_front((key, made.clone()));
        while held.0.len() > BLOCKS || held.1 > BYTES && held.0.len() > 1 {
            held.1 -= held.0.pop_back().map_or(0, |b| b.1.len());
        }
        Ok(made)
    }
}
