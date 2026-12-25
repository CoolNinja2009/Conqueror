//! The two compressions of a usual WIM file: LZX as WIM has it, and XPRESS with Huffman codes (MS-XCA). Each chunk of a resource is on its
//! own. The input comes from outside: a wrong code gives None.

/// The bits of a chunk: words of 16 bits, the highest bit first.
struct Bits<'a> {
    data: &'a [u8],
    at: usize,
    hold: u32,
    have: u32,
}
impl<'a> Bits<'a> {
    fn new(data: &'a [u8]) -> Bits<'a> {
        Bits { data, at: 0, hold: 0, have: 0 }
    }
    /// At least `n` bits (up to 16) in `hold`. Behind the end there are zeros.
    #[inline]
    fn need(&mut self, n: u32) {
        if self.have < n {
            let word = match self.data.get(self.at..self.at + 2) {
                Some(b) => u32::from(u16::from_le_bytes([b[0], b[1]])),
                None => 0,
            };
            self.at += 2;
            self.hold |= word << (16 - self.have);
            self.have += 16;
        }
    }
    #[inline]
    fn take(&mut self, n: u32) -> u32 {
        if n == 0 {
            return 0;
        }
        if n > 16 {
            let high = self.take(n - 16);
            return high << 16 | self.take(16);
        }
        self.need(n);
        let v = self.hold >> (32 - n);
        self.hold <<= n;
        self.have -= n;
        v
    }
    /// The next byte that is not in the bits.
    fn byte(&mut self) -> Option<u8> {
        let b = *self.data.get(self.at)?;
        self.at += 1;
        Some(b)
    }
    /// True when the stream took more than the data has.
    fn past(&self) -> bool {
        self.at > self.data.len() + 4
    }
}

const FAST: u32 = 10;

/// A canonical Huffman code with at most 16 bits.
struct Codes {
    /// For the next `FAST` bits: symbol << 5 | length. 0: a longer code.
    fast: Vec<u16>,
    /// For each length: the first code behind the ones of this length (left in 16 bits), the first code and the place of its symbol.
    limit: [u32; 17],
    first: [u32; 17],
    place: [u32; 17],
    symbols: Vec<u16>,
}
impl Codes {
    fn new(lengths: &[u8]) -> Option<Codes> {
        let mut count = [0u32; 17];
        for l in lengths {
            *count.get_mut(usize::from(*l))? += 1;
        }
        count[0] = 0;
        let mut c = Codes { fast: vec![0; 1 << FAST], limit: [0; 17], first: [0; 17], place: [0; 17], symbols: Vec::new() };
        let (mut code, mut place) = (0u32, 0u32);
        for l in 1..=16 {
            code <<= 1;
            (c.first[l], c.place[l]) = (code, place);
            code += count[l];
            place += count[l];
            if code > 1 << l {
                return None;
            }
            c.limit[l] = code << (16 - l);
        }
        c.symbols = vec![0; place as usize];
        let mut next = c.place;
        for (s, l) in lengths.iter().enumerate().filter(|(_, l)| **l > 0) {
            let l = usize::from(*l);
            c.symbols[next[l] as usize] = s as u16;
            let code = c.first[l] + next[l] - c.place[l];
            next[l] += 1;
            if l as u32 <= FAST {
                let from = (code << (FAST - l as u32)) as usize;
                c.fast[from..from + (1 << (FAST - l as u32))].fill((s as u16) << 5 | l as u16);
            }
        }
        Some(c)
    }
    #[inline]
    fn read(&self, b: &mut Bits) -> Option<usize> {
        b.need(16);
        let f = self.fast[(b.hold >> (32 - FAST)) as usize];
        if f != 0 {
            let l = u32::from(f & 31);
            b.hold <<= l;
            b.have -= l;
            return Some(usize::from(f >> 5));
        }
        let word = b.hold >> 16;
        for l in 1..=16 {
            if word < self.limit[l] {
                let code = (word >> (16 - l)).checked_sub(self.first[l])?;
                b.hold = if l == 32 { 0 } else { b.hold << l };
                b.have -= l as u32;
                return self.symbols.get((self.place[l] + code) as usize).map(|s| usize::from(*s));
            }
        }
        None
    }
}

/// Copies `len` bytes from `back` bytes before `at`.
#[inline]
fn repeat(out: &mut [u8], at: usize, back: usize, len: usize) -> Option<()> {
    let from = at.checked_sub(back).filter(|_| back > 0)?;
    if at.checked_add(len)? > out.len() {
        return None;
    }
    if back >= len {
        out.copy_within(from..from + len, at);
    } else {
        for i in 0..len {
            out[at + i] = out[from + i];
        }
    }
    Some(())
}

/// One chunk of XPRESS with Huffman codes.
pub fn xpress(data: &[u8], out: &mut [u8]) -> Option<()> {
    let lengths: Vec<u8> = data.get(..256)?.iter().flat_map(|b| [b & 15, b >> 4]).collect();
    let codes = Codes::new(&lengths)?;
    let mut b = Bits::new(&data[256..]);
    let mut at = 0;
    while at < out.len() {
        let s = codes.read(&mut b)?;
        if s < 256 {
            out[at] = s as u8;
            at += 1;
            continue;
        }
        let (mut len, bits) = (s & 15, s as u32 >> 4 & 15);
        // the bytes of a long length are behind the word that the bits have now
        b.need(16);
        if len == 15 {
            len = 15 + usize::from(b.byte()?);
            if len == 15 + 255 {
                len = usize::from(u16::from_le_bytes([b.byte()?, b.byte()?]));
            }
        }
        let back = 1usize << bits | b.take(bits) as usize;
        repeat(out, at, back, len + 3)?;
        at += len + 3;
        if b.past() {
            return None;
        }
    }
    (!b.past()).then_some(())
}

const SLOTS: [usize; 7] = [30, 32, 34, 36, 38, 42, 50];
const E8_SIZE: i32 = 12_000_000;

fn extra_bits(slot: usize) -> u32 {
    if slot < 4 { 0 } else { ((slot / 2 - 1) as u32).min(17) }
}

/// Reads new code lengths. They come as differences from the old ones.
fn lengths(b: &mut Bits, old: &mut [u8]) -> Option<()> {
    let mut small = [0u8; 20];
    small.iter_mut().for_each(|l| *l = b.take(4) as u8);
    let codes = Codes::new(&small)?;
    let mut i = 0;
    while i < old.len() {
        let (n, value) = match codes.read(b)? {
            s @ 0..=16 => (1, (old[i] + 17 - s as u8) % 17),
            17 => (4 + b.take(4) as usize, 0),
            18 => (20 + b.take(5) as usize, 0),
            _ => {
                let n = 4 + b.take(1) as usize;
                let s = codes.read(b).filter(|s| *s <= 16)?;
                (n, (old[i] + 17 - s as u8) % 17)
            }
        };
        let end = (i + n).min(old.len());
        // some encoders write a run past the end
        old[i..end].fill(value);
        i += n;
    }
    Some(())
}

/// One chunk of LZX with a window of `window` bytes (a power of two from 32 KiB to 2 MiB). `cabinet`: the form in a CAB file, which has a
/// bit before the blocks, and three bytes for each length of a block. The tests use it.
pub fn lzx(data: &[u8], out: &mut [u8], window: u32, cabinet: bool) -> Option<()> {
    let order = window.trailing_zeros();
    let slots = *SLOTS.get(order.checked_sub(15)? as usize).filter(|_| window.is_power_of_two())?;
    let mut base = [0u32; 51];
    for s in 0..50 {
        base[s + 1] = base[s] + (1 << extra_bits(s));
    }
    let mut b = Bits::new(data);
    let mut translate = !cabinet;
    if cabinet && b.take(1) != 0 {
        translate = b.take(32) as i32 == E8_SIZE;
    }
    let mut main = vec![0u8; 256 + slots * 8];
    let mut long = [0u8; 249];
    let mut recent = [1u32; 3];
    let mut at = 0;
    while at < out.len() {
        let kind = b.take(3);
        let size = if cabinet {
            b.take(24)
        } else if b.take(1) != 0 {
            32768
        } else {
            let n = b.take(16);
            if order >= 16 { n << 8 | b.take(8) } else { n }
        } as usize;
        let end = at.checked_add(size).filter(|e| size > 0 && *e <= out.len())?;
        let aligned = match kind {
            1 => None,
            2 => {
                let mut l = [0u8; 8];
                l.iter_mut().for_each(|l| *l = b.take(3) as u8);
                Some(Codes::new(&l)?)
            }
            3 => {
                // to the next word: a word that is complete is left out
                if b.have == 0 {
                    b.at += 2;
                }
                (b.hold, b.have) = (0, 0);
                for r in &mut recent {
                    *r = u32::from_le_bytes(*data.get(b.at..)?.first_chunk()?);
                    b.at += 4;
                }
                out[at..end].copy_from_slice(data.get(b.at..b.at + size)?);
                b.at += size.next_multiple_of(2);
                at = end;
                continue;
            }
            _ => return None,
        };
        let (literals, matches) = main.split_at_mut(256);
        lengths(&mut b, literals)?;
        lengths(&mut b, matches)?;
        lengths(&mut b, &mut long)?;
        let (codes, more) = (Codes::new(&main)?, Codes::new(&long)?);
        while at < end {
            let s = codes.read(&mut b)?;
            if s < 256 {
                out[at] = s as u8;
                at += 1;
                continue;
            }
            let (mut len, slot) = ((s - 256) & 7, (s - 256) >> 3);
            if len == 7 {
                len += more.read(&mut b)?;
            }
            len += 2;
            let back = match slot {
                0 => recent[0],
                1 | 2 => {
                    recent.swap(0, slot);
                    recent[0]
                }
                _ => {
                    let bits = extra_bits(slot);
                    let low = match &aligned {
                        Some(a) if bits >= 3 => b.take(bits - 3) << 3 | a.read(&mut b)? as u32,
                        _ => b.take(bits),
                    };
                    recent = [base[slot] + low - 2, recent[0], recent[1]];
                    recent[0]
                }
            };
            if at + len > end {
                return None;
            }
            repeat(out, at, back as usize, len)?;
            at += len;
        }
        if b.past() {
            return None;
        }
    }
    if translate {
        untranslate(out);
    }
    Some(())
}

/// The targets of x86 calls are absolute in the packed data.
fn untranslate(out: &mut [u8]) {
    let Some(most) = out.len().checked_sub(10) else { return };
    let mut i = 0;
    while i < most {
        if out[i] != 0xE8 {
            i += 1;
            continue;
        }
        let v = i32::from_le_bytes([out[i + 1], out[i + 2], out[i + 3], out[i + 4]]);
        let new = if (0..E8_SIZE).contains(&v) { Some(v - i as i32) } else if v < 0 && v >= -(i as i32) { Some(v + E8_SIZE) } else { None };
        if let Some(n) = new {
            out[i + 1..i + 5].copy_from_slice(&n.to_le_bytes());
        }
        i += 5;
    }
}
