//! A small APFS container from the format description (Apple File System Reference): an old superblock in block 0,
//! the newest one in the checkpoint area, the object maps, and the tree of one volume with two leaves.
use std::io::Write;

use super::*;

pub const BS: usize = 4096;
const BLOCKS: usize = 256;
const XID: u64 = 5;

pub fn checksum(b: &[u8]) -> u64 {
    const M: u64 = 0xffff_ffff;
    let (mut a, mut c) = (0u64, 0u64);
    for w in b[8..].as_chunks::<4>().0 {
        a = (a + u64::from(u32::from_le_bytes(*w))) % M;
        c = (c + a) % M;
    }
    let low = M - (a + c) % M;
    let high = M - (a + low) % M;
    high << 32 | low
}

#[derive(Clone, Copy)]
pub struct Options {
    /// The names of the volumes and whether each one is encrypted.
    pub volumes: &'static [(&'static str, bool)],
}
pub const ONE: Options = Options { volumes: &[("Macintosh HD", false)] };

struct Container {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    next: u64,
}

type Records = Vec<(Vec<u8>, Vec<u8>)>;

impl Container {
    fn take(&mut self, len: usize) -> u64 {
        let at = self.next;
        self.next += len.div_ceil(BS).max(1) as u64;
        at
    }
    fn store(&mut self, content: &[u8]) -> u64 {
        let at = self.take(content.len());
        put(&mut self.data, at as usize * BS, content);
        at
    }
    /// An object: the checksum comes last.
    fn object(&mut self, block: u64, mut b: Vec<u8>) {
        b.resize(BS, 0);
        let sum = checksum(&b);
        p64(&mut b, 0, sum);
        put(&mut self.data, block as usize * BS, &b);
        self.meta.push((block * BS as u64, BS as u64));
    }

    /// One node of a B-tree. `fixed`: the offsets have no lengths.
    fn node(&mut self, block: u64, root: bool, level: u16, fixed: bool, records: &[(Vec<u8>, Vec<u8>)]) {
        let mut b = vec![0; BS];
        p16(&mut b, 32, u16::from(root) | if level == 0 { 2 } else { 0 } | if fixed { 4 } else { 0 });
        p16(&mut b, 34, level);
        p32(&mut b, 36, records.len() as u32);
        let size = if fixed { 4 } else { 8 };
        let table = records.len() * size;
        p16(&mut b, 42, table as u16);
        let area = 56 + table;
        let end = BS - if root { 40 } else { 0 };
        let (mut k, mut v) = (0, 0);
        for (i, (key, value)) in records.iter().enumerate() {
            v += value.len();
            let at = 56 + i * size;
            p16(&mut b, at, k as u16);
            if fixed {
                p16(&mut b, at + 2, v as u16);
            } else {
                p16(&mut b, at + 2, key.len() as u16);
                p16(&mut b, at + 4, v as u16);
                p16(&mut b, at + 6, value.len() as u16);
            }
            put(&mut b, area + k, key);
            put(&mut b, end - v, value);
            k += key.len();
        }
        assert!(area + k < end - v, "the node is full");
        self.object(block, b);
    }

    /// An object map with the pairs (object, transaction, block). Gives its block.
    fn omap(&mut self, entries: &[(u64, u64, u64)]) -> u64 {
        let (head, tree) = (self.take(BS), self.take(BS));
        let records: Records = entries
            .iter()
            .map(|(oid, xid, block)| {
                let mut value = vec![0; 16];
                p32(&mut value, 4, BS as u32);
                p64(&mut value, 8, *block);
                ([oid.to_le_bytes(), xid.to_le_bytes()].concat(), value)
            })
            .collect();
        self.node(tree, true, 0, true, &records);
        let mut b = vec![0; BS];
        p64(&mut b, 48, tree);
        self.object(head, b);
        head
    }
}

fn head(id: u64, kind: u64) -> Vec<u8> {
    (id | kind << 60).to_le_bytes().to_vec()
}

fn inode(records: &mut Records, id: u64, mode: u16, bsd: u32, size: Option<u64>) {
    let mut v = vec![0; 92];
    p64(&mut v, 8, id);
    p64(&mut v, 24, 1_700_000_000 * 1_000_000_000);
    p32(&mut v, 68, bsd);
    p16(&mut v, 80, mode);
    // the extra fields: a name, and the length of the content
    let mut extra = vec![(4u8, b"name\0".to_vec())];
    if let Some(size) = size {
        let mut stream = vec![0; 40];
        p64(&mut stream, 0, size);
        extra.push((8, stream));
    }
    v.extend((extra.len() as u16).to_le_bytes());
    v.extend(0u16.to_le_bytes());
    for (kind, data) in &extra {
        v.extend([*kind, 0]);
        v.extend((data.len() as u16).to_le_bytes());
    }
    for (_, data) in &extra {
        v.extend(data);
        v.resize(v.len() + (data.len().next_multiple_of(8) - data.len()), 0);
    }
    records.push((head(id, 3), v));
}

fn name(records: &mut Records, parent: u64, text: &str, id: u64) {
    let mut k = head(parent, 9);
    // a volume without case has a hash before the name
    k.extend(((text.len() as u32 + 1) | 0x1234 << 10).to_le_bytes());
    k.extend(text.as_bytes());
    k.push(0);
    let mut v = id.to_le_bytes().to_vec();
    v.resize(18, 0);
    records.push((k, v));
}

fn extent(records: &mut Records, id: u64, at: u64, length: u64, block: u64) {
    let mut k = head(id, 8);
    k.extend(at.to_le_bytes());
    let mut v = length.to_le_bytes().to_vec();
    v.extend(block.to_le_bytes());
    v.extend([0; 8]);
    records.push((k, v));
}

fn attribute(records: &mut Records, id: u64, text: &str, flags: u16, value: &[u8]) {
    let mut k = head(id, 4);
    k.extend((text.len() as u16 + 1).to_le_bytes());
    k.extend(text.as_bytes());
    k.push(0);
    let mut v = flags.to_le_bytes().to_vec();
    v.extend((value.len() as u16).to_le_bytes());
    v.extend(value);
    records.push((k, v));
}

fn zlib(data: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

fn decmpfs(method: u32, size: usize, data: &[u8]) -> Vec<u8> {
    let mut v = b"fpmc".to_vec();
    v.extend(method.to_le_bytes());
    v.extend((size as u64).to_le_bytes());
    v.extend(data);
    v
}

/// The records of a volume and the files that a reader finds.
fn volume(c: &mut Container) -> (Records, Vec<(String, Vec<u8>)>) {
    let mut r = Records::new();
    let mut files = Vec::new();
    inode(&mut r, 2, 0o040_755, 0, None);
    inode(&mut r, 16, 0o040_755, 0, None);
    name(&mut r, 2, "Folder", 16);

    // two pieces with a hole
    let (a, b) = (content(1, 2 * BS), content(2, BS));
    let (at_a, at_b) = (c.store(&a), c.store(&b));
    let size = 4 * BS - 9;
    let mut want = vec![0; size];
    want[..2 * BS].copy_from_slice(&a);
    want[3 * BS..].copy_from_slice(&b[..BS - 9]);
    for (id, parent, path, text) in [(17, 2, "/pieces.bin", "pieces.bin"), (18, 16, "/Folder/clone.bin", "clone.bin")] {
        // the clone has the same blocks
        inode(&mut r, id, 0o100_644, 0, Some(size as u64));
        name(&mut r, parent, text, id);
        extent(&mut r, id, 0, 2 * BS as u64, at_a);
        extent(&mut r, id, 2 * BS as u64, BS as u64, 0);
        extent(&mut r, id, 3 * BS as u64, BS as u64, at_b);
        files.push((path.to_string(), want.clone()));
    }

    let text: Vec<u8> = (0..2000).map(|i| (i % 41) as u8).collect();
    inode(&mut r, 19, 0o100_644, 0x20, None);
    name(&mut r, 2, "zlib inline", 19);
    attribute(&mut r, 19, "com.apple.decmpfs", 2, &decmpfs(3, text.len(), &zlib(&text)));
    files.push(("/zlib inline".into(), text));

    let big: Vec<u8> = (0..100_000).map(|i| (i / 5 % 253) as u8).collect();
    let units: Vec<Vec<u8>> = big.chunks(65536).map(zlib).collect();
    let fork = super::hfsplus::resource_fork(&units);
    let at = c.store(&fork);
    inode(&mut r, 20, 0o100_644, 0x20, None);
    name(&mut r, 2, "zlib fork", 20);
    attribute(&mut r, 20, "com.apple.decmpfs", 2, &decmpfs(4, big.len(), &[]));
    let mut stream = 900u64.to_le_bytes().to_vec();
    stream.extend((fork.len() as u64).to_le_bytes());
    stream.resize(48, 0);
    attribute(&mut r, 20, "com.apple.ResourceFork", 1, &stream);
    extent(&mut r, 900, 0, fork.len().next_multiple_of(BS) as u64, at);
    files.push(("/zlib fork".into(), big));

    inode(&mut r, 21, 0o120_777, 0, None);
    name(&mut r, 2, "symlink", 21);
    attribute(&mut r, 21, "com.apple.fs.symlink", 2, b"pieces.bin\0");
    files.push(("/symlink".into(), Vec::new()));
    // the order of a real tree: the object, then the type
    r.sort_by_key(|(k, _)| {
        let h = u64::from_le_bytes(k[..8].try_into().unwrap());
        (h & 0x0fff_ffff_ffff_ffff, h >> 60)
    });
    (r, files)
}

pub fn build(options: Options) -> Image {
    let mut c = Container { data: vec![0; BLOCKS * BS], meta: Vec::new(), next: 8 };
    let mut files = Vec::new();
    let mut folders = Vec::new();
    let one = options.volumes.len() == 1;
    let mut supers = Vec::new();
    for (n, &(volume_name, encrypted)) in options.volumes.iter().enumerate() {
        let (records, own) = volume(&mut c);
        if !encrypted {
            let prefix = if one { String::new() } else { format!("/{volume_name}") };
            files.extend(own.into_iter().map(|(p, d)| (format!("{prefix}{p}"), d)));
            folders.push(format!("{prefix}/Folder"));
            if !one {
                folders.push(prefix);
            }
        }
        // the tree: a root with two leaves, all of them virtual objects
        let half = records.len() / 2;
        let (root, left, right) = (c.take(BS), c.take(BS), c.take(BS));
        c.node(left, false, 0, false, &records[..half]);
        c.node(right, false, 0, false, &records[half..]);
        let index: Records = vec![(records[0].0.clone(), 1001u64.to_le_bytes().to_vec()), (records[half].0.clone(), 1002u64.to_le_bytes().to_vec())];
        c.node(root, true, 1, false, &index);
        // an old version of the root, and one from a later transaction that the checkpoint does not have
        let omap = c.omap(&[(1000, 1, 3), (1000, XID, root), (1000, XID + 9, 3), (1001, 2, left), (1002, 2, right)]);
        let mut s = vec![0; BS];
        put(&mut s, 32, b"APSB");
        p64(&mut s, 56, 1);
        p64(&mut s, 128, omap);
        p64(&mut s, 136, 1000);
        p64(&mut s, 184, 5);
        p64(&mut s, 192, 2);
        p64(&mut s, 264, u64::from(!encrypted));
        put(&mut s, 704, volume_name.as_bytes());
        let at = c.take(BS);
        c.object(at, s);
        supers.push((2000 + n as u64, XID, at));
    }
    let omap = c.omap(&supers);
    let nx = |xid: u64, omap: u64| {
        let mut s = vec![0; BS];
        p64(&mut s, 16, xid);
        put(&mut s, 32, b"NXSB");
        p32(&mut s, 36, BS as u32);
        p64(&mut s, 40, BLOCKS as u64);
        // the checkpoint area: blocks 1 to 4
        p32(&mut s, 104, 4);
        p64(&mut s, 112, 1);
        p64(&mut s, 160, omap);
        for (n, v) in supers.iter().enumerate() {
            p64(&mut s, 184 + n * 8, v.0);
        }
        s
    };
    // block 0 and one checkpoint are old and point to no object map
    let old = nx(1, 6);
    c.object(0, old.clone());
    c.object(1, old);
    c.object(2, nx(XID, omap));
    // a newer superblock with a wrong checksum does not count
    let mut bad = nx(XID + 1, 6);
    p64(&mut bad, 0, 1);
    put(&mut c.data, 3 * BS, &bad);
    assert!(c.next < BLOCKS as u64);
    Image { data: c.data, meta: c.meta, files, folders, deleted: Vec::new(), cluster: BS as u64 }
}
