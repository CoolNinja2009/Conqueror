//! Fixtures of the start media: WIM files, discs, EFI programs and packed files. All of them are made here or come from `tests/data`.
#![allow(dead_code)]
use std::io::{Read, Write};
use std::path::PathBuf;
use std::sync::atomic::{AtomicU32, Ordering};

use sha1::{Digest, Sha1};

use crate::common::{p16, p32, p64, put};

/// A file of `tests/data`, unpacked.
pub fn data(name: &str) -> Vec<u8> {
    let path = format!("{}/tests/data/{name}.gz", env!("CARGO_MANIFEST_DIR"));
    let mut out = Vec::new();
    flate2::read::GzDecoder::new(std::fs::File::open(path).unwrap()).read_to_end(&mut out).unwrap();
    out
}

/// A folder of one test. It goes away at the end.
pub struct Tmp(pub PathBuf);
impl Tmp {
    pub fn new() -> Tmp {
        static N: AtomicU32 = AtomicU32::new(0);
        let p = std::env::temp_dir().join(format!("cq-media-{}-{}", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        Tmp(p)
    }
    pub fn path(&self, name: &str) -> String {
        self.0.join(name).to_string_lossy().into_owned()
    }
    pub fn write(&self, name: &str, data: &[u8]) -> String {
        let p = self.0.join(name);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(&p, data).unwrap();
        p.to_string_lossy().into_owned()
    }
}
impl Drop for Tmp {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

pub fn gz(data: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
    e.write_all(data).unwrap();
    e.finish().unwrap()
}
pub fn zst(data: &[u8]) -> Vec<u8> {
    let mut e = zstd::Encoder::new(Vec::new(), 1).unwrap();
    e.include_checksum(true).unwrap();
    e.write_all(data).unwrap();
    e.finish().unwrap()
}
pub fn xz(data: &[u8]) -> Vec<u8> {
    let mut o = lzma_rust2::XzOptions::with_preset(1);
    o.set_block_size(std::num::NonZeroU64::new(1 << 20));
    let mut e = lzma_rust2::XzWriter::new(Vec::new(), o).unwrap();
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

/// A ZIP archive of (name, content, packed).
pub fn zip(files: &[(&str, &[u8], bool)]) -> Vec<u8> {
    let (mut out, mut list) = (Vec::new(), Vec::new());
    for (name, data, packed) in files {
        let mut crc = flate2::Crc::new();
        crc.update(data);
        let body = if *packed {
            let mut e = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::fast());
            e.write_all(data).unwrap();
            e.finish().unwrap()
        } else {
            data.to_vec()
        };
        let mut h = vec![0u8; 26];
        p16(&mut h, 0, 20);
        p16(&mut h, 4, if *packed { 8 } else { 0 });
        p32(&mut h, 10, crc.sum());
        p32(&mut h, 14, body.len() as u32);
        p32(&mut h, 18, data.len() as u32);
        p16(&mut h, 22, name.len() as u16);
        let at = out.len() as u32;
        out.extend(b"PK\x03\x04");
        out.extend(&h);
        out.extend(name.as_bytes());
        out.extend(body);
        list.extend(b"PK\x01\x02\x14\x00");
        list.extend(&h);
        list.extend([0; 10]);
        list.extend(at.to_le_bytes());
        list.extend(name.as_bytes());
    }
    let at = out.len() as u32;
    let mut e = vec![0u8; 22];
    put(&mut e, 0, b"PK\x05\x06");
    p16(&mut e, 8, files.len() as u16);
    p16(&mut e, 10, files.len() as u16);
    p32(&mut e, 12, list.len() as u32);
    p32(&mut e, 16, at);
    out.extend(list);
    out.extend(e);
    out
}

pub const PLAIN: u32 = 0;
pub const XPRESS: u32 = 0x2_0002;
pub const LZX: u32 = 0x4_0002;

/// A resource of a WIM: the stored bytes, and what they are.
pub struct Res {
    pub stored: Vec<u8>,
    pub plain: Vec<u8>,
    pub flags: u8,
}
pub fn stored(plain: Vec<u8>) -> Res {
    Res { stored: plain.clone(), plain, flags: 0 }
}
/// A resource with packed chunks: a chunk is (stored, plain).
pub fn packed(chunks: &[(Vec<u8>, Vec<u8>)]) -> Res {
    let mut list = Vec::new();
    let mut at = 0u32;
    for c in &chunks[..chunks.len() - 1] {
        at += c.0.len() as u32;
        list.extend(at.to_le_bytes());
    }
    Res { stored: [vec![list], chunks.iter().map(|c| c.0.clone()).collect()].concat().concat(), plain: chunks.iter().map(|c| c.1.clone()).collect::<Vec<_>>().concat(), flags: 4 }
}

/// The size of each edition, with zeros so a test can put another number there.
pub const EDITION_SIZE: &str = "00000000000001000000";
pub fn xml(images: &[&str]) -> Vec<u8> {
    let mut t = String::from("\u{feff}<WIM><TOTALBYTES>1</TOTALBYTES>");
    for (i, n) in images.iter().enumerate() {
        t += &format!("<IMAGE INDEX=\"{}\"><TOTALBYTES>{EDITION_SIZE}</TOTALBYTES><WINDOWS><ARCH>9</ARCH><VERSION><MAJOR>10</MAJOR><MINOR>0</MINOR><BUILD>26100</BUILD></VERSION></WINDOWS><NAME>{n}</NAME></IMAGE>", i + 1);
    }
    t += "</WIM>";
    t.encode_utf16().flat_map(u16::to_le_bytes).collect()
}

/// A WIM file. The resources with the flag 2 are metadata.
pub fn wim(kind: u32, images: &[&str], list: &[Res]) -> Vec<u8> {
    let mut out = vec![0u8; 208];
    let mut table = Vec::new();
    for r in list {
        let mut e = vec![0u8; 50];
        p64(&mut e, 0, r.stored.len() as u64 | u64::from(r.flags) << 56);
        p64(&mut e, 8, out.len() as u64);
        p64(&mut e, 16, r.plain.len() as u64);
        p16(&mut e, 24, 1);
        p32(&mut e, 26, 1);
        put(&mut e, 30, &Sha1::digest(&r.plain));
        table.extend(e);
        out.extend(&r.stored);
    }
    let text = xml(images);
    let at = out.len() as u64;
    put(&mut out, 0, b"MSWIM\0\0\0");
    p32(&mut out, 8, 208);
    p32(&mut out, 12, 0x10D00);
    p32(&mut out, 16, kind | 0x80);
    p32(&mut out, 20, if kind == 0 { 0 } else { 32768 });
    put(&mut out, 24, &[7; 16]);
    p16(&mut out, 40, 1);
    p16(&mut out, 42, 1);
    p32(&mut out, 44, images.len() as u32);
    for (h, at, len) in [(48, at, table.len() as u64), (72, at + table.len() as u64, text.len() as u64)] {
        p64(&mut out, h, len | 2 << 56);
        p64(&mut out, h + 8, at);
        p64(&mut out, h + 16, len);
    }
    p32(&mut out, 120, 1);
    // an integrity table, which a split leaves out
    let end = out.len() as u64 + (table.len() + text.len()) as u64;
    out.extend(table);
    out.extend(text);
    p64(&mut out, 124, 32 | 2 << 56);
    p64(&mut out, 132, end);
    p64(&mut out, 140, 32);
    out.extend([5; 32]);
    out
}

/// A WIM with metadata, packed and stored resources.
pub fn windows_wim(big: usize) -> Vec<u8> {
    let (p1, x) = (data("media_plain.bin"), data("media_wim.lzx"));
    let p2 = data("media_plain2.bin");
    let mut meta = packed(&[(x.clone(), p2.clone())]);
    meta.flags |= 2;
    let mut meta2 = stored(vec![1; 3000]);
    meta2.flags |= 2;
    let mut list = vec![stored(p1.clone()), meta, packed(&[(x.clone(), p2.clone()), (p1.clone(), p1), (x, p2)]), meta2];
    list.extend((0..big).map(|i| stored(crate::common::content(i as u64 + 50, 100_000 + i * 777))));
    wim(LZX, &["Windows 11 Home", "Windows 11 Pro"], &list)
}

/// An EFI program with a certificate that has this name.
pub fn efi(signer: Option<&str>) -> Vec<u8> {
    let mut b = vec![0u8; 3000];
    put(&mut b, 0, b"MZ");
    p32(&mut b, 60, 128);
    put(&mut b, 128, b"PE\0\0");
    p16(&mut b, 128 + 24, 0x20B);
    if let Some(s) = signer {
        let mut c = vec![0u8; 600];
        put(&mut c, 100, s.as_bytes());
        p32(&mut b, 128 + 24 + 112 + 32, 3000);
        p32(&mut b, 128 + 24 + 112 + 36, 600);
        b.extend(c);
    }
    b
}
pub const MS: &str = "Microsoft Corporation UEFI CA 2011";

/// A disc with these files. The names are Joliet names.
pub fn iso(label: &str, files: &[(&str, &[u8])]) -> Vec<u8> {
    let t = Tmp::new();
    for (name, data) in files {
        t.write(&format!("in/{name}"), data);
    }
    let plan = conqueror_disk::image::iso::Plan::new(&t.0.join("in"), label, &mut |p, e| panic!("{p:?} {e}"), &|| Ok(())).unwrap();
    let mut f = std::fs::File::create(t.0.join("out")).unwrap();
    plan.write(&mut f, &mut |p, e| panic!("{p:?} {e}"), &mut |_| Ok(())).unwrap();
    drop(f);
    let mut d = std::fs::read(t.0.join("out")).unwrap();
    d.resize(plan.size() as usize, 0);
    d
}

/// An El Torito catalog for UEFI and BIOS, in a sector that the disc does not use.
pub fn torito(d: &mut Vec<u8>) {
    let at = d.len();
    assert!(at % 2048 == 0);
    // the descriptor takes the place of the terminator
    let i = (16..32).find(|i| d[i * 2048] == 255).unwrap() * 2048;
    d[i..i + 2048].fill(0);
    put(d, i, b"\0CD001\x01EL TORITO SPECIFICATION");
    p32(d, i + 71, (at / 2048) as u32);
    let mut c = vec![0u8; 2048];
    c[0] = 1;
    put(&mut c, 30, &[0x55, 0xAA]);
    c[32] = 0x88;
    c[64] = 0x91;
    c[65] = 0xEF;
    c[96] = 0x88;
    d.extend(c);
}

/// A PE file for x64 with these sections and a signature.
pub fn pe(sections: &[(&[u8], Vec<u8>)], signer: &str) -> Vec<u8> {
    let mut b = vec![0u8; 1024];
    put(&mut b, 0, b"MZ");
    p32(&mut b, 60, 128);
    put(&mut b, 128, b"PE\0\0");
    p16(&mut b, 128 + 4, 0x8664);
    p16(&mut b, 128 + 6, sections.len() as u16);
    p16(&mut b, 128 + 20, 240);
    p16(&mut b, 128 + 24, 0x20B);
    for (i, (name, data)) in sections.iter().enumerate() {
        let h = 128 + 24 + 240 + i * 40;
        put(&mut b, h, name);
        p32(&mut b, h + 8, data.len() as u32);
        let raw = data.len().next_multiple_of(512);
        p32(&mut b, h + 16, raw as u32);
        let at = b.len();
        p32(&mut b, h + 20, at as u32);
        b.extend(data);
        b.resize(at + raw, 0);
    }
    let at = b.len();
    let mut c = vec![0u8; 600];
    put(&mut c, 100, signer.as_bytes());
    p32(&mut b, 128 + 24 + 112 + 32, at as u32);
    p32(&mut b, 128 + 24 + 112 + 36, 600);
    b.extend(c);
    b
}

/// A small module of GRUB: an ELF file with its name in `.modname`.
fn module(name: &str) -> Vec<u8> {
    let mut b = vec![0u8; 64 + 3 * 64];
    put(&mut b, 0, b"\x7FELF\x02\x01\x01");
    p64(&mut b, 40, 64);
    p16(&mut b, 58, 64);
    p16(&mut b, 60, 3);
    p16(&mut b, 62, 2);
    let strings = b"\0.modname\0.shstrtab\0";
    for (i, name_at, data) in [(1usize, 1u32, [name.as_bytes(), b"\0"].concat()), (2, 10, strings.to_vec())] {
        let h = 64 + i * 64;
        p32(&mut b, h, name_at);
        let at = b.len() as u64;
        p64(&mut b, h + 24, at);
        p64(&mut b, h + 32, data.len() as u64);
        b.extend(data);
    }
    b.resize(b.len().next_multiple_of(8), 0);
    b
}

/// A signed GRUB with its prefix, its first configuration and its modules.
pub fn grub(prefix: &str, config: &str, modules: &[&str], generation: u32) -> Vec<u8> {
    let mut list = Vec::new();
    let mut add = |kind: u32, data: Vec<u8>| {
        let mut data = data;
        data.resize(data.len().next_multiple_of(8), 0);
        list.extend(kind.to_le_bytes());
        list.extend((data.len() as u32 + 8).to_le_bytes());
        list.extend(data);
    };
    modules.iter().for_each(|m| add(0, module(m)));
    if !config.is_empty() {
        add(2, [config.as_bytes(), b"\0"].concat());
    }
    add(3, [prefix.as_bytes(), b"\0"].concat());
    let mut m = vec![0u8; 24];
    put(&mut m, 0, b"mimg");
    p64(&mut m, 8, 24);
    p64(&mut m, 16, 24 + list.len() as u64);
    m.extend(list);
    pe(&[(b"mods", m), (b".sbat", format!("sbat,1,x\ngrub,{generation},Free Software Foundation,grub,2.12,x\n").into_bytes())], "A distribution")
}
pub const MODULES: [&str; 9] = ["normal", "part_gpt", "fat", "search", "search_fs_uuid", "chain", "echo", "sleep", "test"];

/// A shim that Microsoft signed.
pub fn shim(generation: u32, signer: &str) -> Vec<u8> {
    let name: Vec<u8> = "\\grubx64.efi".encode_utf16().flat_map(u16::to_le_bytes).collect();
    pe(&[(b".data", name), (b".sbat", format!("sbat,1,x\nshim,{generation},UEFI shim,shim,1,x\n").into_bytes())], signer)
}
