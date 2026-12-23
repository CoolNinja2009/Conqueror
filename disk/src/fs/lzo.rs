//! The decompression of LZO1X, which btrfs uses. From the description of the stream format in the documents of Linux
//! (Documentation/staging/lzo.rst). Safe code only: a wrong stream gives None.

/// Decompresses one stream into at most `most` bytes. None: the stream is wrong or its output is longer.
pub fn decompress(data: &[u8], most: usize) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(most.min(1 << 17));
    let mut at = 0usize;
    // the number of literals of the last instruction: 0, 1 to 3, or 4 for a long run
    let mut state = 0usize;
    let byte = |at: &mut usize| -> Option<usize> {
        let b = *data.get(*at)?;
        *at += 1;
        Some(usize::from(b))
    };
    // a length: the bits of the instruction, or more bytes when they are 0
    let length = |at: &mut usize, t: usize, mask: usize| -> Option<usize> {
        if t & mask != 0 {
            return Some(t & mask);
        }
        let mut n = mask;
        loop {
            match byte(at)? {
                0 => n = n.checked_add(255).filter(|n| *n <= most + 255)?,
                b => return Some(n + b),
            }
        }
    };
    let literals = |at: &mut usize, out: &mut Vec<u8>, n: usize| -> Option<()> {
        let part = data.get(*at..at.checked_add(n)?)?;
        if out.len() + n > most {
            return None;
        }
        out.extend_from_slice(part);
        *at += n;
        Some(())
    };
    let first = usize::from(*data.first()?);
    if first > 17 {
        at = 1;
        let n = first - 17;
        literals(&mut at, &mut out, n)?;
        state = n.min(4);
    }
    loop {
        let t = byte(&mut at)?;
        let (len, distance, next) = if t >= 64 {
            let h = byte(&mut at)?;
            let len = if t >= 128 { 5 + (t >> 5 & 3) } else { 3 + (t >> 5 & 1) };
            (len, (h << 3) + (t >> 2 & 7) + 1, t & 3)
        } else if t >= 16 {
            let (len, base) = if t >= 32 { (2 + length(&mut at, t, 31)?, 1) } else { (2 + length(&mut at, t, 7)?, 16384 + ((t & 8) << 11)) };
            let d = byte(&mut at)? | byte(&mut at)? << 8;
            if t < 32 && base + (d >> 2) == 16384 {
                // the end of the stream
                return (at == data.len()).then_some(out);
            }
            (len, base + (d >> 2), d & 3)
        } else if state == 0 {
            let n = 3 + length(&mut at, t, 15)?;
            literals(&mut at, &mut out, n)?;
            state = 4;
            continue;
        } else {
            let h = byte(&mut at)?;
            let (len, base) = if state == 4 { (3, 2049) } else { (2, 1) };
            (len, (h << 2) + (t >> 2) + base, t & 3)
        };
        if distance > out.len() || out.len() + len > most {
            return None;
        }
        // the source and the target can overlap
        let from = out.len() - distance;
        for i in 0..len {
            out.push(out[from + i]);
        }
        state = next;
        literals(&mut at, &mut out, next)?;
    }
}
