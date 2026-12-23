//! A gzip or zstd file as a row of bytes with reads at any place. A read goes forward from the nearest known place. gzip can keep
//! its state, so there are many known places. zstd can't: a read back starts at an earlier reader or at the start of the file.
use std::collections::VecDeque;
use std::io;
use std::sync::{Arc, Mutex};

use miniz_oxide::inflate::core::{decompress, inflate_flags, DecompressorOxide};
use miniz_oxide::inflate::TINFLStatus;
use zstd::stream::raw::{Decoder, InBuffer, Operation, OutBuffer};

use super::{bad, pieces, Src};

const UNIT: usize = 256 << 10;
const CACHE: usize = 96;
const RING: usize = 32 << 10;
const INPUT: usize = 128 << 10;
const MOST_MARKS: usize = 1024;
/// zstd: the readers that stay open.
const MOST_READERS: usize = 3;

pub fn crc32(crc: u32, data: &[u8]) -> u32 {
    static TABLE: std::sync::OnceLock<[u32; 256]> = std::sync::OnceLock::new();
    let table = TABLE.get_or_init(|| std::array::from_fn(|i| (0..8).fold(i as u32, |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 })));
    data.iter().fold(crc, |c, b| table[usize::from((c as u8) ^ b)] ^ (c >> 8))
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kind {
    Plain,
    Gzip,
    Zstd,
}

pub fn kind(head: &[u8]) -> Kind {
    if head.starts_with(&[0x1F, 0x8B, 8]) {
        Kind::Gzip
    } else if head.starts_with(&[0x28, 0xB5, 0x2F, 0xFD]) || head.len() >= 4 && head[0] & 0xF0 == 0x50 && head[1..4] == [0x2A, 0x4D, 0x18] {
        Kind::Zstd
    } else {
        Kind::Plain
    }
}

#[derive(Clone)]
struct Gzip {
    /// None: at the start of a member.
    d: Option<Box<DecompressorOxide>>,
    ring: Vec<u8>,
    at: usize,
    crc: u32,
    length: u32,
    /// Output that belongs to the next unit.
    rest: Vec<u8>,
}

enum Coder {
    Gzip(Gzip),
    Zstd { d: Decoder<'static>, open: bool },
}

/// A place in the output and all that is necessary to go on from there.
struct Reader {
    /// The place in the file, after what the coder used.
    input: u64,
    output: u64,
    coder: Coder,
    ended: bool,
}

struct State {
    readers: Vec<Reader>,
    /// gzip: (output, input, state), by output.
    marks: Vec<(u64, u64, Gzip)>,
    every: u64,
    most: usize,
    cache: VecDeque<(u64, Arc<Vec<u8>>)>,
    end: Option<u64>,
}

pub struct Packed {
    src: Src,
    pub kind: Kind,
    state: Mutex<State>,
}

/// The input from one place on, in pieces.
struct Input<'a> {
    src: &'a Src,
    at: u64,
    buf: Vec<u8>,
    used: usize,
}
impl Input<'_> {
    /// The bytes that come next. Empty: the end of the file.
    fn some(&mut self) -> io::Result<&[u8]> {
        if self.used == self.buf.len() {
            self.at += self.used as u64;
            let n = (self.src.size() - self.at).min(INPUT as u64) as usize;
            self.buf = self.src.vec(self.at, n)?;
            self.used = 0;
        }
        Ok(&self.buf[self.used..])
    }
    fn place(&self) -> u64 {
        self.at + self.used as u64
    }
    fn byte(&mut self) -> io::Result<u8> {
        let b = *self.some()?.first().ok_or_else(|| bad("the file ends too early"))?;
        self.used += 1;
        Ok(b)
    }
    fn array<const N: usize>(&mut self) -> io::Result<[u8; N]> {
        let mut a = [0; N];
        for x in &mut a {
            *x = self.byte()?;
        }
        Ok(a)
    }
}

impl Gzip {
    fn new() -> Gzip {
        Gzip { d: None, ring: vec![0; RING], at: 0, crc: !0, length: 0, rest: Vec::new() }
    }

    fn header(input: &mut Input) -> io::Result<()> {
        let h: [u8; 10] = input.array()?;
        if h[..3] != [0x1F, 0x8B, 8] || h[3] & 0xE0 != 0 {
            return Err(bad("a gzip header is wrong"));
        }
        if h[3] & 4 != 0 {
            let n = u16::from_le_bytes(input.array()?);
            for _ in 0..n {
                input.byte()?;
            }
        }
        for flag in [8, 16] {
            if h[3] & flag != 0 {
                while input.byte()? != 0 {}
            }
        }
        if h[3] & 2 != 0 {
            input.array::<2>()?;
        }
        Ok(())
    }

    /// Adds up to 32 KiB to `out`. False: the end of the file.
    fn step(&mut self, input: &mut Input, out: &mut Vec<u8>) -> io::Result<bool> {
        let Some(d) = &mut self.d else {
            // zeros can fill the end of the file
            while input.place() > 0 && input.some()?.first() == Some(&0) {
                input.used += 1;
            }
            if input.some()?.is_empty() {
                return Ok(false);
            }
            Gzip::header(input)?;
            (self.d, self.at, self.crc, self.length) = (Some(Box::default()), 0, !0, 0);
            return Ok(true);
        };
        let data = input.some()?;
        if data.is_empty() {
            return Err(bad("the file ends too early"));
        }
        let (status, used, n) = decompress(d, data, &mut self.ring, self.at, inflate_flags::TINFL_FLAG_HAS_MORE_INPUT);
        let new = &self.ring[self.at..self.at + n];
        out.extend_from_slice(new);
        self.crc = crc32(self.crc, new);
        self.length = self.length.wrapping_add(n as u32);
        self.at = (self.at + n) % RING;
        input.used += used;
        match status {
            TINFLStatus::Done => {
                let (crc, length) = (u32::from_le_bytes(input.array()?), u32::from_le_bytes(input.array()?));
                if crc != !self.crc || length != self.length {
                    return Err(bad("the checksum of a gzip file is wrong"));
                }
                self.d = None;
            }
            TINFLStatus::NeedsMoreInput | TINFLStatus::HasMoreOutput if used + n > 0 => {}
            _ => return Err(bad("the compressed data is wrong")),
        }
        Ok(true)
    }
}

fn zstd_step(d: &mut Decoder<'static>, open: &mut bool, input: &mut Input, out: &mut Vec<u8>, most: usize) -> io::Result<bool> {
    let wrong = |_| bad("the compressed data is wrong");
    let data = input.some()?;
    if data.is_empty() && !*open {
        return Ok(false);
    }
    if !*open {
        d.reinit().map_err(wrong)?;
        *open = true;
    }
    let ended = data.is_empty();
    let old = out.len();
    out.resize(old + most.min(128 << 10), 0);
    let mut from = InBuffer::around(data);
    let mut to = OutBuffer::around(&mut out[old..]);
    let left = d.run(&mut from, &mut to).map_err(wrong)?;
    let (used, n) = (from.pos(), to.pos());
    out.truncate(old + n);
    input.used += used;
    if left == 0 {
        *open = false;
    } else if used + n == 0 {
        return Err(if ended { bad("the file ends too early") } else { bad("the compressed data is wrong") });
    }
    Ok(true)
}

impl Reader {
    fn new(kind: Kind) -> io::Result<Reader> {
        let coder = if kind == Kind::Gzip { Coder::Gzip(Gzip::new()) } else { Coder::Zstd { d: Decoder::new()?, open: false } };
        Ok(Reader { input: 0, output: 0, coder, ended: false })
    }

    /// The next unit. It is shorter at the end.
    fn unit(&mut self, src: &Src) -> io::Result<Vec<u8>> {
        let mut input = Input { src, at: self.input, buf: Vec::new(), used: 0 };
        let mut out = Vec::with_capacity(UNIT + RING);
        if let Coder::Gzip(g) = &mut self.coder {
            out.append(&mut g.rest);
        }
        while out.len() < UNIT && !self.ended {
            let most = UNIT - out.len();
            let more = match &mut self.coder {
                Coder::Gzip(g) => g.step(&mut input, &mut out)?,
                Coder::Zstd { d, open } => zstd_step(d, open, &mut input, &mut out, most)?,
            };
            self.ended = !more;
        }
        if let Coder::Gzip(g) = &mut self.coder {
            g.rest = out.split_off(out.len().min(UNIT));
        }
        self.input = input.place();
        self.output += out.len() as u64;
        Ok(out)
    }
}

impl Packed {
    /// The files are one row of bytes.
    pub fn open(src: Src) -> io::Result<Packed> {
        let kind = kind(&src.vec(0, src.size().min(4) as usize)?);
        let state = State { readers: Vec::new(), marks: Vec::new(), every: 4 << 20, most: MOST_MARKS, cache: VecDeque::new(), end: None };
        Ok(Packed { src, kind, state: Mutex::new(state) })
    }

    pub fn file_size(&self) -> u64 {
        self.src.size()
    }
    pub fn parts(&self) -> u32 {
        self.src.parts()
    }

    /// Unit `u`, or an empty one after the end.
    fn unit(&self, s: &mut State, u: u64) -> io::Result<Arc<Vec<u8>>> {
        if let Some(c) = s.cache.iter().find(|c| c.0 == u) {
            return Ok(c.1.clone());
        }
        let start = u * UNIT as u64;
        if s.end.is_some_and(|e| start >= e) {
            return Ok(Arc::default());
        }
        let near = s.readers.iter().enumerate().filter(|(_, r)| r.output <= start && !r.ended).max_by_key(|(_, r)| r.output).map(|(i, r)| (i, r.output));
        let mark = s.marks[..s.marks.partition_point(|m| m.0 <= start)].last();
        let mut reader = match (near, mark) {
            (_, Some(m)) if near.is_none_or(|n| n.1 < m.0) => Reader { input: m.1, output: m.0, coder: Coder::Gzip(m.2.clone()), ended: false },
            (Some((i, _)), _) => s.readers.remove(i),
            (None, _) => Reader::new(self.kind)?,
        };
        let mut unit = Arc::default();
        while reader.output <= start && !reader.ended {
            let from = reader.output;
            // a reader with an error goes away
            unit = Arc::new(reader.unit(&self.src)?);
            if reader.ended {
                s.end = Some(reader.output);
            } else if let Coder::Gzip(g) = &reader.coder {
                if reader.output >= s.marks.last().map_or(0, |m| m.0) + s.every {
                    s.marks.push((reader.output, reader.input, g.clone()));
                    if s.marks.len() > s.most {
                        let mut i = 0;
                        s.marks.retain(|_| {
                            i += 1;
                            i % 2 == 0
                        });
                        s.every *= 2;
                    }
                }
            }
            if s.cache.len() >= CACHE {
                s.cache.pop_front();
            }
            s.cache.push_back((from / UNIT as u64, unit.clone()));
        }
        if self.kind == Kind::Gzip {
            s.readers.clear();
        } else if s.readers.len() >= MOST_READERS {
            s.readers.remove(0);
        }
        s.readers.push(reader);
        Ok(unit)
    }

    pub fn read(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if self.kind == Kind::Plain {
            return self.src.read(offset, buf);
        }
        let mut s = self.state.lock().map_err(|_| io::Error::other("lock"))?;
        for (u, inside, out) in pieces(offset, buf, UNIT as u64) {
            let unit = self.unit(&mut s, u)?;
            let from = unit.get(inside as usize..inside as usize + out.len()).ok_or_else(|| bad("the file ends too early"))?;
            out.copy_from_slice(from);
        }
        Ok(())
    }

    /// Reads on after the last byte that counts, so the checksum at the end of the file is compared.
    pub fn finish(&self, end: u64) -> io::Result<()> {
        if self.kind == Kind::Plain {
            return Ok(());
        }
        let mut s = self.state.lock().map_err(|_| io::Error::other("lock"))?;
        let u = end / UNIT as u64;
        self.unit(&mut s, u)?;
        self.unit(&mut s, u + 1).map(drop)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn reads_at_any_place() {
        let mut x = 88172645463325252u64;
        let mut next = move || {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            x
        };
        // text and noise, larger than the cache
        let mut data = Vec::new();
        while data.len() < 40 << 20 {
            let n = next();
            if n % 3 == 0 {
                data.extend((0..2000).flat_map(|_| next().to_le_bytes()));
            } else {
                data.extend(format!("line {} ", n % 1000).repeat(1000).as_bytes());
            }
        }
        data.truncate((40 << 20) + 12_345);
        let half = data.len() / 2 + 7;
        let gz = |d: &[u8]| {
            let mut e = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
            e.write_all(d).and_then(|_| e.finish()).expect("gzip")
        };
        let zst = |d: &[u8]| zstd::stream::encode_all(d, 1).expect("zstd");
        for (name, file) in [("gz", [gz(&data[..half]), gz(&data[half..])].concat()), ("zst", [zst(&data[..half]), zst(&data[half..])].concat())] {
            let path = std::env::temp_dir().join(format!("cq-packed-{}.{name}", std::process::id()));
            std::fs::write(&path, &file).expect("write");
            let p = Packed::open(Src::open(&path, false).expect("open")).expect("open");
            {
                let mut s = p.state.lock().expect("lock");
                (s.every, s.most) = (1 << 20, 8);
            }
            let mut buf = vec![0; 700_000];
            for i in 0..60 {
                let n = 1 + next() as usize % buf.len();
                let at = if i == 5 { data.len() - n } else { next() as usize % (data.len() - n) };
                p.read(at as u64, &mut buf[..n]).expect("read");
                assert!(buf[..n] == data[at..at + n], "{name} at {at}");
            }
            assert!(p.read(data.len() as u64 - 1, &mut [0; 2]).is_err());
            p.finish(data.len() as u64).expect("the end");
            assert!(p.state.lock().expect("lock").marks.len() <= 8);
            drop(p);
            let _ = std::fs::remove_file(path);
        }
    }
}
