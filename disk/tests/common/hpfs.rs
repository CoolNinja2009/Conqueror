//! A small HPFS volume from the format description: trees of extents (anodes), trees of names (dnodes), code pages,
//! replaced bad sectors, and the attributes with which Linux marks links and pipes.
use crate::common::*;

const S: usize = 512;
const SECTORS: usize = 12_000;
const TIME: u32 = 1_700_000_000;

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    next: usize,
    /// Bad sectors and their spare sectors.
    fixes: Vec<(u32, u32)>,
}

/// What a name needs: the name in its code page, the index of the page, the fnode, the size and the attributes.
struct Name {
    raw: Vec<u8>,
    page: u8,
    fnode: u32,
    size: u32,
    attributes: u8,
}

type Runs = Vec<(u32, u32, u32)>;

impl Volume {
    fn take(&mut self, n: usize) -> u32 {
        self.next += n;
        assert!(self.next <= SECTORS);
        (self.next - n) as u32
    }
    fn w32(&mut self, sector: u32, at: usize, v: u32) {
        p32(&mut self.data, sector as usize * S + at, v);
    }
    /// Writes the content in pieces of `most` sectors, with a free sector between two pieces.
    fn store(&mut self, content: &[u8], most: usize) -> Runs {
        let mut runs = Vec::new();
        for (i, part) in content.chunks(most * S).enumerate() {
            let n = part.len().div_ceil(S);
            let at = self.take(n + 1);
            put(&mut self.data, at as usize * S, part);
            runs.push(((i * most) as u32, n as u32, at));
        }
        runs
    }
    /// Writes the header and the entries of a node with extents or with pointers.
    fn node(&mut self, sector: u32, at: usize, room: usize, leaf: &Runs, down: &[(u32, u32)]) {
        let base = sector as usize * S + at;
        let (size, used) = if down.is_empty() { (12, leaf.len()) } else { (8, down.len()) };
        assert!(used <= room / size);
        self.data[base] = if down.is_empty() { 0 } else { 0x80 };
        self.data[base + 4] = (room / size - used) as u8;
        self.data[base + 5] = used as u8;
        p16(&mut self.data, base + 6, (8 + used * size) as u16);
        for (i, r) in leaf.iter().enumerate() {
            for (n, v) in [r.0, r.1, r.2].into_iter().enumerate() {
                p32(&mut self.data, base + 8 + i * 12 + n * 4, v);
            }
        }
        for (i, r) in down.iter().enumerate() {
            p32(&mut self.data, base + 8 + i * 8, r.0);
            p32(&mut self.data, base + 12 + i * 8, r.1);
        }
    }
    fn anode(&mut self, leaf: &Runs, down: &[(u32, u32)]) -> u32 {
        let at = self.take(1);
        self.w32(at, 0, 0x37e4_0aae);
        self.w32(at, 4, at);
        self.node(at, 12, 480, leaf, down);
        self.meta.push((u64::from(at) * 512, 512));
        at
    }
    /// The fnode of a file. More than 8 extents go to anodes, which have `each` entries.
    fn file(&mut self, runs: &Runs, size: u32, each: usize) -> u32 {
        let at = self.take(1);
        self.w32(at, 0, 0xf7e4_0aae);
        self.w32(at, 160, size);
        p16(&mut self.data, at as usize * S + 184, 196);
        self.meta.push((u64::from(at) * 512, 200));
        if runs.len() <= 8 {
            self.node(at, 56, 96, runs, &[]);
            return at;
        }
        // the bound of a pointer is the first sector after its part, and the last bound has no end
        let bound = |r: &Runs| r.last().map_or(0, |l| l.0 + l.1);
        let mut level: Vec<(u32, u32)> = runs.chunks(each).map(|c| (bound(&c.to_vec()), self.anode(&c.to_vec(), &[]))).collect();
        while level.len() > 12 {
            level = level.chunks(each).map(|c| (c.last().unwrap().0, self.anode(&Vec::new(), c))).collect();
        }
        level.last_mut().unwrap().0 = u32::MAX;
        self.node(at, 56, 96, &Vec::new(), &level);
        at
    }
    fn attribute(&mut self, fnode: u32, name: &[u8], value: &[u8]) {
        let base = fnode as usize * S;
        let used = usize::from(u16::from_le_bytes([self.data[base + 52], self.data[base + 53]]));
        let at = base + 196 + used;
        self.data[at + 1] = name.len() as u8;
        p16(&mut self.data, at + 2, value.len() as u16);
        put(&mut self.data, at + 4, name);
        put(&mut self.data, at + 5 + name.len(), value);
        p16(&mut self.data, base + 52, (used + 5 + name.len() + value.len()) as u16);
    }
    /// A dnode with the names, and a tree below it when they do not fit into one.
    fn dnode(&mut self, names: &[Name], up: u32, root: bool) -> u32 {
        const MOST: usize = 24;
        let at = self.take(4);
        let base = at as usize * S;
        self.w32(at, 0, 0x77e4_0aae);
        self.w32(at, 8, u32::from(root));
        self.w32(at, 12, up);
        self.w32(at, 16, at);
        let mut pos = 20;
        let mut entry = |v: &mut Volume, flags: u8, n: &Name, down: Option<u32>| {
            let len = (31 + n.raw.len()).next_multiple_of(4) + if down.is_some() { 4 } else { 0 };
            assert!(pos + len <= 2048);
            let e = base + pos;
            p16(&mut v.data, e, len as u16);
            v.data[e + 2] = flags | if down.is_some() { 4 } else { 0 };
            v.data[e + 3] = n.attributes;
            p32(&mut v.data, e + 4, n.fnode);
            p32(&mut v.data, e + 8, TIME);
            p32(&mut v.data, e + 12, n.size);
            p32(&mut v.data, e + 16, TIME + 1);
            p32(&mut v.data, e + 20, TIME - 1);
            v.data[e + 29] = n.page;
            v.data[e + 30] = n.raw.len() as u8;
            put(&mut v.data, e + 31, &n.raw);
            if let Some(d) = down {
                p32(&mut v.data, e + len - 4, d);
            }
            pos += len;
        };
        let end = Name { raw: vec![0xff], page: 0, fnode: 0, size: 0, attributes: 0 };
        if root {
            entry(self, 1, &Name { raw: vec![1, 1], page: 0, fnode: up, size: 0, attributes: 0x10 }, None);
        }
        if names.len() <= MOST {
            for n in names {
                entry(self, 0, n, None);
            }
            entry(self, 8, &end, None);
        } else {
            // the names between the separators are in the dnodes below
            let part = names.len().div_ceil(6);
            for c in names.chunks(part) {
                let (n, before) = c.split_last().unwrap();
                let down = (!before.is_empty()).then(|| self.dnode(before, at, false));
                entry(self, 0, n, down);
            }
            let last = self.dnode(&[], at, false);
            entry(self, 8, &end, Some(last));
        }
        p32(&mut self.data, base + 4, pos as u32);
        self.meta.push((base as u64, pos as u64));
        at
    }
    fn folder(&mut self, fnode: u32, mut names: Vec<Name>) {
        names.sort_by(|a, b| a.raw.cmp(&b.raw));
        let top = self.dnode(&names, fnode, true);
        self.w32(fnode, 0, 0xf7e4_0aae);
        self.data[fnode as usize * S + 55] = 1;
        self.node(fnode, 56, 96, &vec![(0, 0, top)], &[]);
        self.meta.push((u64::from(fnode) * 512, 80));
    }
    /// Moves a sector to a spare one. The old place gets other bytes.
    fn bad(&mut self, sector: u32) {
        let to = self.take(1);
        let from = sector as usize * S;
        self.data.copy_within(from..from + S, to as usize * S);
        self.data[from..from + S].fill(0xbb);
        self.fixes.push((sector, to));
    }
}

/// `odd`: with a name in a code page that the reader does not know.
pub fn build(odd: bool) -> Image {
    let mut v = Volume { data: vec![0; SECTORS * S], meta: vec![(16 * 512, 100), (17 * 512, 48)], next: 24, fixes: Vec::new() };
    let (fixes, pages, root) = (v.take(4), v.take(1), v.take(1));
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut top = Vec::new();
    let mut data_of_pieces = 0;
    // the name on the disk, its code page, the path, the content, the most sectors of a piece, the entries of an anode
    let plan: Vec<(&[u8], u8, &str, Vec<u8>, usize, usize)> = vec![
        (b"empty", 0, "/empty", Vec::new(), 1, 40),
        (b"small.txt", 0, "/small.txt", b"Hello, OS/2".to_vec(), 1, 40),
        (b"blocks.bin", 0, "/blocks.bin", content(1, 9000), 100, 40),
        (b"pieces.bin", 0, "/pieces.bin", content(2, 15 * 512 + 9), 2, 40),
        (b"many pieces.bin", 0, "/many pieces.bin", content(3, 130 * 512 + 100), 1, 40),
        // 3 levels: 3 extents in an anode, so 60 anodes with extents and 20 anodes with pointers
        (b"deep tree.bin", 0, "/deep tree.bin", content(4, 180 * 512), 1, 3),
        (b"Gr\x94\xe1e", 0, "/Größe", b"437".to_vec(), 1, 40),
        (b"\xb5\xd0 850", 1, "/Áð 850", b"850".to_vec(), 1, 40),
        (b"\x80\xc4\xff 1252", 2, "/€Äÿ 1252", b"1252".to_vec(), 1, 40),
    ];
    for (raw, page, path, data, most, each) in plan {
        let runs = v.store(&data, most);
        if path == "/pieces.bin" {
            data_of_pieces = runs[3].2 + 1;
        }
        let fnode = v.file(&runs, data.len() as u32, each);
        top.push(Name { raw: raw.to_vec(), page, fnode, size: data.len() as u32, attributes: 0x20 });
        files.push((path.into(), data));
    }
    // a program made the file longer, but wrote only the first 700 bytes. The bytes after them on the disk are old.
    let runs = v.store(&content(5, 2048), 4);
    let fnode = v.file(&runs, 700, 40);
    top.push(Name { raw: b"half".to_vec(), page: 0, fnode, size: 2000, attributes: 0x21 });
    let mut half = content(5, 700);
    half.resize(2000, 0);
    files.push(("/half".into(), half));
    for (name, key, value) in [("link", &b"SYMLINK"[..], &b"small.txt"[..]), ("pipe", b"MODE", &[0xa4, 0x11])] {
        let fnode = v.file(&Vec::new(), 0, 40);
        v.attribute(fnode, b"UID", &[1, 0]);
        v.attribute(fnode, key, value);
        top.push(Name { raw: name.into(), page: 0, fnode, size: 0, attributes: 0 });
        files.push((format!("/{name}"), Vec::new()));
    }
    if odd {
        let fnode = v.file(&Vec::new(), 0, 40);
        top.push(Name { raw: b"\x83\x65".to_vec(), page: 3, fnode, size: 0, attributes: 0 });
        files.push(("/âe".into(), Vec::new()));
    }
    let (sub, deep) = (v.take(1), v.take(1));
    top.push(Name { raw: b"Folder".to_vec(), page: 0, fnode: sub, size: 0, attributes: 0x10 });
    let mut names = vec![Name { raw: b"deep".to_vec(), page: 0, fnode: deep, size: 0, attributes: 0x10 }];
    for i in 0..400 {
        let data = format!("file {i}").into_bytes();
        let runs = v.store(&data, 1);
        let fnode = v.file(&runs, data.len() as u32, 40);
        names.push(Name { raw: format!("many {i}").into_bytes(), page: 0, fnode, size: data.len() as u32, attributes: 0x20 });
        files.push((format!("/Folder/many {i}"), data));
    }
    let runs = v.store(b"at the bottom", 1);
    let bottom = v.file(&runs, 13, 40);
    files.push(("/Folder/deep/bottom".into(), b"at the bottom".to_vec()));
    v.folder(deep, vec![Name { raw: b"bottom".to_vec(), page: 0, fnode: bottom, size: 13, attributes: 0 }]);
    v.folder(sub, names);
    v.folder(root, top);

    // bad sectors: in the middle of the content of a file, an fnode, and the third sector of the names of a folder
    let names_of_sub = u32::from_le_bytes(v.data[sub as usize * S + 72..sub as usize * S + 76].try_into().unwrap());
    for s in [data_of_pieces, bottom, names_of_sub, names_of_sub + 2] {
        v.bad(s);
    }
    for (i, (from, to)) in v.fixes.clone().into_iter().enumerate() {
        v.w32(fixes, i * 4, from);
        v.w32(fixes, (20 + i) * 4, to);
    }
    v.meta.push((u64::from(fixes) * 512, 160));

    v.w32(pages, 0, 0x4945_21f7);
    v.w32(pages, 4, 4);
    for (i, page) in [437, 850, 1004, 932].into_iter().enumerate() {
        p16(&mut v.data, pages as usize * S + 16 + i * 16, i as u16);
        p16(&mut v.data, pages as usize * S + 18 + i * 16, page);
    }
    v.meta.push((u64::from(pages) * 512, 80));

    // the start sector has the form of FAT
    let b = &mut v.data;
    put(b, 0, &[0xeb, 0x3c, 0x90]);
    put(b, 3, b"IBM 20.0");
    p16(b, 11, 512);
    b[13] = 1;
    p16(b, 14, 1);
    b[16] = 2;
    p16(b, 17, 512);
    p16(b, 19, SECTORS as u16);
    b[21] = 0xf8;
    p16(b, 22, 40);
    b[38] = 0x28;
    put(b, 43, b"WARP 4     ");
    put(b, 54, b"HPFS    ");
    p16(b, 510, 0xaa55);

    for (at, n) in [(0, 0xf995_e849), (4, 0xfa53_e9c5), (8, 0x0202), (12, root), (16, SECTORS as u32), (48, 400)] {
        v.w32(16, at, n);
    }
    for (at, n) in [(0, 0xf991_1849), (4, 0xfa52_29c5), (8, 4), (12, fixes), (16, v.fixes.len() as u32), (20, 20), (32, pages), (36, 4)] {
        v.w32(17, at, n);
    }
    Image { data: v.data, meta: v.meta, files, folders: vec!["/Folder".into(), "/Folder/deep".into()], deleted: Vec::new(), cluster: 512 }
}
