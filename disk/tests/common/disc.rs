//! Makes a small UDF volume with the sectors of a stick or a hard disk, from ECMA-167.
use super::*;

const TIME: [u8; 12] = [0, 0x10, 0xE7, 0x07, 11, 14, 22, 13, 20, 0, 0, 0];

fn tag(b: &mut [u8], id: u16, at: u32) {
    let len = b.len() - 16;
    let crc = b[16..].iter().fold(0u16, |c, x| (0..8).fold(c ^ u16::from(*x) << 8, |c, _| if c & 0x8000 != 0 { c << 1 ^ 0x1021 } else { c << 1 }));
    p16(b, 0, id);
    p16(b, 2, 2);
    p16(b, 8, crc);
    p16(b, 10, len as u16);
    p32(b, 12, at);
    b[4] = 0;
    b[4] = b[..16].iter().fold(0u8, |s, x| s.wrapping_add(*x));
}
fn cs0(s: &str) -> Vec<u8> {
    if s.chars().all(|c| (c as u32) < 256) { [8].into_iter().chain(s.chars().map(|c| c as u8)).collect() } else { [16].into_iter().chain(s.encode_utf16().flat_map(u16::to_be_bytes)).collect() }
}

struct Udf {
    bs: usize,
    /// The blocks of the partition.
    part: Vec<u8>,
}
impl Udf {
    fn add(&mut self, d: &[u8]) -> u32 {
        let at = self.part.len() / self.bs;
        self.part.extend_from_slice(d);
        self.part.resize(self.part.len().next_multiple_of(self.bs), 0);
        at as u32
    }
    /// A file entry. A short content goes into the entry, a long one into two extents with a space between them.
    fn entry(&mut self, kind: u8, d: &[u8]) -> u32 {
        let mut e = vec![0u8; 176];
        e[16 + 11] = kind;
        p64(&mut e, 56, d.len() as u64);
        put(&mut e, 84, &TIME);
        if d.len() + 176 <= self.bs {
            p16(&mut e, 34, 3);
            p32(&mut e, 172, d.len() as u32);
            e.extend_from_slice(d);
        } else {
            let cut = (d.len() / 2).next_multiple_of(self.bs);
            let parts = [&d[..cut.min(d.len())], &d[cut.min(d.len())..]];
            for p in parts.into_iter().filter(|p| !p.is_empty()) {
                let at = self.add(p);
                self.add(b"another file");
                e.extend_from_slice(&(p.len() as u32).to_le_bytes());
                e.extend_from_slice(&at.to_le_bytes());
            }
            let n = e.len() as u32 - 176;
            p32(&mut e, 172, n);
        }
        let at = (self.part.len() / self.bs) as u32;
        tag(&mut e, 261, at);
        self.add(&e)
    }
    fn folder(&mut self, list: &[(&str, u32, bool)]) -> u32 {
        let mut d = Vec::new();
        for (name, at, folder) in [("", 0, true)].iter().chain(list) {
            let name = if name.is_empty() { Vec::new() } else { cs0(name) };
            let mut f = vec![0u8; 38];
            p16(&mut f, 16, 1);
            f[18] = u8::from(*folder) << 1 | u8::from(name.is_empty()) << 3;
            f[19] = name.len() as u8;
            p32(&mut f, 20, self.bs as u32);
            p32(&mut f, 24, *at);
            f.extend_from_slice(&name);
            f.resize(f.len().next_multiple_of(4), 0);
            tag(&mut f, 257, 0);
            d.extend_from_slice(&f);
        }
        self.entry(4, &d)
    }
}

/// A UDF volume whose sectors and blocks have this size.
pub fn udf(bs: usize) -> Image {
    let mut u = Udf { bs, part: vec![0; bs] };
    let files: Vec<(String, Vec<u8>)> = vec![("/empty.txt".into(), Vec::new()), ("/small.txt".into(), b"small\n".to_vec()), ("/large.bin".into(), content(5, 100_001)), ("/many/Füße 日本語.txt".into(), b"names\n".to_vec())];
    let mut list: Vec<(String, u32)> = files.iter().map(|f| (f.0.clone(), u.entry(5, &f.1))).collect();
    let extra: Vec<(String, Vec<u8>)> = (0..150).map(|i| (format!("/many/file with a name {i}.txt"), format!("file {i}\n").into_bytes())).collect();
    list.extend(extra.iter().map(|f| (f.0.clone(), u.entry(5, &f.1))));
    let sub: Vec<(&str, u32, bool)> = list.iter().filter_map(|l| l.0.strip_prefix("/many/").map(|n| (n, l.1, false))).collect();
    let many = u.folder(&sub);
    let top: Vec<(&str, u32, bool)> = list.iter().filter(|l| !l.0.starts_with("/many/")).map(|l| (&l.0[1..], l.1, false)).chain([("many", many, true)]).collect();
    let root = u.folder(&top);
    let mut set = vec![0u8; 512];
    p32(&mut set, 400, bs as u32);
    p32(&mut set, 404, root);
    tag(&mut set, 256, 0);
    put(&mut u.part, 0, &set);

    // the partition comes after the anchor at sector 256 and the descriptors
    let start = 300.max(40_960 / bs + 1);
    let mut data = vec![0u8; start * bs];
    for (i, id) in [b"BEA01", b"NSR02", b"TEA01"].into_iter().enumerate() {
        let at = 32_768 + i * bs.max(2048);
        put(&mut data, at + 1, id);
        data[at + 6] = 1;
    }
    let blocks = (u.part.len() / bs) as u32;
    let mut p = vec![0u8; 512];
    p32(&mut p, 16, 2);
    p32(&mut p, 188, start as u32);
    p32(&mut p, 192, blocks);
    tag(&mut p, 5, 260);
    put(&mut data, 260 * bs, &p);
    let mut l = vec![0u8; 446];
    p32(&mut l, 16, 3);
    put(&mut l, 84, &cs0("small disc"));
    l[84 + 127] = 11;
    p32(&mut l, 212, bs as u32);
    p32(&mut l, 248, bs as u32);
    p32(&mut l, 264, 6);
    p32(&mut l, 268, 1);
    put(&mut l, 440, &[1, 6, 1, 0, 0, 0]);
    tag(&mut l, 6, 261);
    put(&mut data, 261 * bs, &l);
    let mut t = vec![0u8; 512];
    tag(&mut t, 8, 262);
    put(&mut data, 262 * bs, &t);
    let mut a = vec![0u8; 512];
    p32(&mut a, 16, (16 * bs) as u32);
    p32(&mut a, 20, 260);
    tag(&mut a, 2, 256);
    put(&mut data, 256 * bs, &a);
    data.extend_from_slice(&u.part);
    let meta = vec![(32_768, 8192), (256 * bs as u64, 7 * bs as u64), ((start * bs) as u64, u.part.len() as u64)];
    Image { data, meta, files: files.into_iter().chain(extra).collect(), folders: vec!["/many".into()], deleted: Vec::new(), cluster: 2048 }
}
