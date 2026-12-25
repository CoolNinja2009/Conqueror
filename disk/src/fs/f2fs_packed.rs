//! The decompression of the clusters of F2FS: LZ4 blocks, LZO1X, LZO-RLE and zstd. Safe code only: a wrong stream gives None.
//! LZO-RLE follows the text in the documents of Linux (Documentation/staging/lzo.rst), and the decoder of LZ4 is in `erofs_unpack.rs`.
use std::io::Read;

use crate::fs::lzo;

pub const LZO: u8 = 0;
pub const LZ4: u8 = 1;
pub const ZSTD: u8 = 2;
pub const LZO_RLE: u8 = 3;

/// The content of a cluster. It must have exactly `size` bytes.
pub fn unpack(method: u8, data: &[u8], size: usize) -> Option<Vec<u8>> {
    let out = match method {
        LZO => lzo::decompress(data, size)?,
        LZ4 => lz4(data, size)?,
        ZSTD => {
            let mut out = Vec::new();
            let mut d = zstd::stream::read::Decoder::with_buffer(data).ok()?.single_frame();
            d.window_log_max(24).ok()?;
            d.take(size as u64 + 1).read_to_end(&mut out).ok()?;
            out
        }
        LZO_RLE => lzo_rle(data, size)?,
        _ => return None,
    };
    (out.len() == size).then_some(out)
}

/// Copies from the output to its end. The source and the target can overlap.
fn copy(out: &mut Vec<u8>, distance: usize, len: usize, most: usize) -> Option<()> {
    if distance == 0 || distance > out.len() || len > most - out.len() {
        return None;
    }
    let from = out.len() - distance;
    for i in 0..len {
        out.push(out[from + i]);
    }
    Some(())
}

fn literals(data: &[u8], at: &mut usize, out: &mut Vec<u8>, n: usize, most: usize) -> Option<()> {
    let part = data.get(*at..at.checked_add(n)?).filter(|_| n <= most - out.len())?;
    out.extend_from_slice(part);
    *at += n;
    Some(())
}

fn byte(data: &[u8], at: &mut usize) -> Option<usize> {
    let b = *data.get(*at)?;
    *at += 1;
    Some(usize::from(b))
}

/// One block of LZ4 without a frame.
pub fn lz4(data: &[u8], most: usize) -> Option<Vec<u8>> {
    crate::fs::erofs::unpack::lz4(data, most, crate::fs::erofs::unpack::End::Whole)
}

/// LZO1X with runs of zeros (version 1 of the stream). A stream of version 0 goes to the usual reader.
pub fn lzo_rle(data: &[u8], most: usize) -> Option<Vec<u8>> {
    if data.len() < 5 || data[0] != 17 || data[1] == 0 {
        return lzo::decompress(if data.len() >= 5 && data[0] == 17 { &data[2..] } else { data }, most);
    }
    let mut out = Vec::with_capacity(most.min(1 << 20));
    let mut at = 2;
    // the number of literals of the last instruction: 0, 1 to 3, or 4 for a long run
    let mut state = 0;
    let length = |at: &mut usize, t: usize, mask: usize| -> Option<usize> {
        if t & mask != 0 {
            return Some(t & mask);
        }
        let mut n = mask;
        loop {
            match byte(data, at)? {
                0 => n = n.checked_add(255)?,
                b => return Some(n + b),
            }
        }
    };
    if data[2] > 17 {
        at = 3;
        let n = usize::from(data[2]) - 17;
        literals(data, &mut at, &mut out, n, most)?;
        state = n.min(4);
    }
    loop {
        let t = byte(data, &mut at)?;
        let next;
        if t >= 64 {
            let distance = (byte(data, &mut at)? << 3) + (t >> 2 & 7) + 1;
            copy(&mut out, distance, if t >= 128 { 5 + (t >> 5 & 3) } else { 3 + (t >> 5 & 1) }, most)?;
            next = t & 3;
        } else if t >= 32 {
            let len = 2 + length(&mut at, t, 31)?;
            let d = byte(data, &mut at)? | byte(data, &mut at)? << 8;
            copy(&mut out, (d >> 2) + 1, len, most)?;
            next = d & 3;
        } else if t >= 16 {
            let two = |at: usize| Some(usize::from(*data.get(at)?) | usize::from(*data.get(at + 1)?) << 8);
            // the check for a run comes before the length: bits that look like a long length are a part of the run
            if t & 0xf8 == 0x18 && two(at)? & 0xfffc == 0xfffc {
                next = two(at)? & 3;
                at += 2;
                let n = (byte(data, &mut at)? << 3 | t & 7) + 4;
                if n > most - out.len() {
                    return None;
                }
                out.resize(out.len() + n, 0);
            } else {
                let len = 2 + length(&mut at, t, 7)?;
                let d = byte(data, &mut at)? | byte(data, &mut at)? << 8;
                let distance = 16384 + ((t & 8) << 11) + (d >> 2);
                if distance == 16384 {
                    return (at == data.len()).then_some(out);
                }
                copy(&mut out, distance, len, most)?;
                next = d & 3;
            }
        } else if state == 0 {
            let n = 3 + length(&mut at, t, 15)?;
            literals(data, &mut at, &mut out, n, most)?;
            state = 4;
            continue;
        } else {
            let far = (byte(data, &mut at)? << 2) + (t >> 2);
            if state == 4 {
                copy(&mut out, far + 2049, 3, most)?;
            } else {
                copy(&mut out, far + 1, 2, most)?;
            }
            next = t & 3;
        }
        literals(data, &mut at, &mut out, next, most)?;
        state = next;
    }
}
