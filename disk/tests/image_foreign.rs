//! Images of other programs: VDI, EWF (.E01) and folders of Clonezilla. The fixtures come from the descriptions of the formats,
//! not from the programs.
mod common;
mod image_common;

use std::io::Write;
use std::path::Path;

use common::{exfat, ext, fat, ntfs, p16, p32, p64, put};
use conqueror_disk::image::{open, Spec};
use image_common::*;
use md5::Digest;
use serde_json::{json, Value};

const MIB: usize = 1 << 20;

/// VDI 1.1 with blocks of 1 MiB in another order than the disk.
fn vdi(disk: &[u8], fixed: bool) -> Vec<u8> {
    let blocks: Vec<&[u8]> = disk.chunks(MIB).collect();
    let mut h = vec![0; 2 * MIB];
    put(&mut h, 0, b"<<< Oracle VM VirtualBox Disk Image >>>\n");
    p32(&mut h, 0x40, 0xBEDA_107F);
    p32(&mut h, 0x44, 0x0001_0001);
    p32(&mut h, 0x48, 400);
    p32(&mut h, 0x4C, if fixed { 2 } else { 1 });
    p32(&mut h, 0x154, MIB as u32);
    p32(&mut h, 0x158, 2 * MIB as u32);
    p32(&mut h, 0x168, 512);
    p64(&mut h, 0x170, disk.len() as u64);
    p32(&mut h, 0x178, MIB as u32);
    p32(&mut h, 0x180, blocks.len() as u32);
    h[0x188..0x198].fill(7);
    let mut data = Vec::new();
    let mut n = 0u32;
    for i in (0..blocks.len()).rev() {
        let zero = blocks[i].iter().all(|b| *b == 0);
        let e = if zero && !fixed {
            if i % 2 == 0 { u32::MAX } else { u32::MAX - 1 }
        } else {
            data.extend(blocks[i]);
            data.resize((n as usize + 1) * MIB, 0);
            n += 1;
            n - 1
        };
        p32(&mut h, MIB + i * 4, e);
    }
    h.extend(data);
    h
}

fn adler(d: &[u8]) -> [u8; 4] {
    let (a, b) = d.iter().fold((1u32, 0u32), |(a, b), x| ((a + u32::from(*x)) % 65521, (b + (a + u32::from(*x)) % 65521) % 65521));
    (b << 16 | a).to_le_bytes()
}
fn zlib(d: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
    e.write_all(d).unwrap();
    e.finish().unwrap()
}

/// The segment files of an EWF image. `per`: chunks in each file. `old`: the data is in the table section, as in the first version.
fn ewf(disk: &[u8], sectors: usize, per: usize, old: bool, md5: bool) -> Vec<Vec<u8>> {
    let size = sectors * 512;
    let chunks: Vec<&[u8]> = disk.chunks(size).collect();
    let mut files = Vec::new();
    let section = |f: &mut Vec<u8>, kind: &str, body: &[u8]| {
        let mut h = vec![0; 72];
        put(&mut h, 0, kind.as_bytes());
        let next = if matches!(kind, "next" | "done") { f.len() } else { f.len() + 76 + body.len() };
        p64(&mut h, 16, next as u64);
        p64(&mut h, 24, 76 + body.len() as u64);
        f.extend(&h);
        f.extend(adler(&h));
        f.extend(body);
    };
    let mut volume = vec![0; if old { 90 } else { 1048 }];
    p32(&mut volume, 0, 1);
    p32(&mut volume, 4, chunks.len() as u32);
    p32(&mut volume, 8, sectors as u32);
    p32(&mut volume, 12, 512);
    p32(&mut volume, 16, (disk.len() / 512) as u32);
    if !old {
        volume[64..80].fill(0xAB);
    }
    volume.extend(adler(&volume.clone()));
    let count = chunks.len().div_ceil(per);
    for (n, group) in chunks.chunks(per).enumerate() {
        let mut f = b"EVF\x09\x0d\x0a\xff\x00\x01".to_vec();
        f.extend((n as u16 + 1).to_le_bytes());
        f.extend([0, 0]);
        if n == 0 {
            section(&mut f, "header2", &zlib(b"about"));
            section(&mut f, "header", &zlib(b"about"));
            section(&mut f, "volume", &volume);
        } else if !old {
            section(&mut f, "data", &volume);
        }
        let (mut data, mut entries) = (Vec::new(), Vec::new());
        let from = f.len() + 76 + if old { 24 + group.len() * 4 } else { 0 };
        for c in group {
            let z = zlib(c);
            let packed = z.len() < c.len();
            entries.extend(((from + data.len()) as u32 | u32::from(packed) << 31).to_le_bytes());
            if packed {
                data.extend(z);
            } else {
                data.extend(*c);
                data.extend(adler(c));
            }
        }
        let mut table = vec![0; 20];
        p32(&mut table, 0, group.len() as u32);
        table.extend(adler(&table.clone()));
        table.extend(&entries);
        if old {
            table.extend(data);
            section(&mut f, "table", &table);
        } else {
            table.extend(adler(&entries));
            section(&mut f, "sectors", &data);
            section(&mut f, "table", &table);
            section(&mut f, "table2", &table);
        }
        if n + 1 < count {
            section(&mut f, "next", &[]);
        } else {
            if md5 {
                let mut h = md5::Md5::digest(disk).to_vec();
                h.resize(32, 0);
                h.extend(adler(&h.clone()));
                section(&mut f, "hash", &h);
            }
            section(&mut f, "done", &[]);
        }
        files.push(f);
    }
    files
}

fn crc(mut c: u32, data: &[u8]) -> u32 {
    for b in data {
        c = (0..8).fold(c ^ u32::from(*b), |c, _| (c >> 1) ^ (0xEDB8_8320 & (c & 1).wrapping_neg()));
    }
    c
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Sum {
    /// Version 0001, with this number of bytes for each checksum.
    Old(usize),
    None,
    Crc(u32),
    /// Without a new start after each checksum.
    Long(u32),
    Xxh64(u32),
    Xxh128(u32),
}

/// An image of partclone: a block is used when it is not zeros, and some zero blocks too.
fn partclone(volume: &[u8], block: usize, sum: Sum) -> Vec<u8> {
    let blocks: Vec<&[u8]> = volume.chunks_exact(block).collect();
    let used: Vec<bool> = blocks.iter().enumerate().map(|(i, b)| i % 50 == 3 || b.iter().any(|b| *b != 0)).collect();
    let count = used.iter().filter(|u| **u).count() as u64;
    let data: Vec<&[u8]> = blocks.iter().zip(&used).filter(|(_, u)| **u).map(|(b, _)| *b).collect();
    let mut f;
    if let Sum::Old(size) = sum {
        f = vec![0; 4160];
        put(&mut f, 0, b"partclone-image");
        put(&mut f, 15, b"EXTFS");
        put(&mut f, 30, b"0001");
        p32(&mut f, 36, block as u32);
        p64(&mut f, 40, volume.len() as u64);
        p64(&mut f, 48, blocks.len() as u64);
        p64(&mut f, 56, count);
        f.extend(used.iter().map(|u| u8::from(*u)));
        f.extend(b"BiTmAgIc");
        let mut c = !0;
        for d in data {
            f.extend(d);
            // the old program used the first byte again and again
            c = crc(c, &vec![d[0]; block]);
            f.extend(c.to_le_bytes());
            f.resize(f.len() + size - 4, 0);
        }
        return f;
    }
    let (mode, size, strip) = match sum {
        Sum::Crc(n) | Sum::Long(n) => (0x20, 4, n),
        Sum::Xxh64(n) => (0x30, 8, n),
        Sum::Xxh128(n) => (0x31, 16, n),
        _ => (0, 0, 0),
    };
    f = vec![0; 106];
    put(&mut f, 0, b"partclone-image");
    put(&mut f, 16, b"0.3.27");
    put(&mut f, 30, b"0002");
    p16(&mut f, 34, 0xC0DE);
    put(&mut f, 36, b"NTFS");
    p64(&mut f, 52, volume.len() as u64);
    p64(&mut f, 60, blocks.len() as u64);
    p64(&mut f, 68, count);
    p64(&mut f, 76, count);
    p32(&mut f, 84, block as u32);
    p32(&mut f, 88, 18);
    p16(&mut f, 92, 2);
    p16(&mut f, 94, 64);
    p16(&mut f, 96, mode);
    p16(&mut f, 98, size);
    p32(&mut f, 100, strip);
    f[104] = u8::from(!matches!(sum, Sum::Long(_)));
    f[105] = 1;
    f.extend(crc(!0, &f.clone()).to_le_bytes());
    let mut map = vec![0; blocks.len().div_ceil(8)];
    used.iter().enumerate().filter(|(_, u)| **u).for_each(|(i, _)| map[i / 8] |= 1 << (i % 8));
    f.extend(&map);
    f.extend(crc(!0, &map).to_le_bytes());
    let mut c = !0;
    for d in data.chunks(if strip == 0 { usize::MAX } else { strip as usize }) {
        let d = d.concat();
        f.extend(&d);
        match sum {
            Sum::Crc(_) => f.extend(crc(!0, &d).to_le_bytes()),
            Sum::Long(_) => {
                c = crc(c, &d);
                f.extend(c.to_le_bytes());
            }
            Sum::Xxh64(_) => f.extend(xxhash_rust::xxh64::xxh64(&d, 0).to_le_bytes()),
            Sum::Xxh128(_) => f.extend(xxhash_rust::xxh3::xxh3_128(&d).to_le_bytes()),
            _ => {}
        }
    }
    f
}

fn gzip(d: &[u8]) -> Vec<u8> {
    let mut e = flate2::GzBuilder::new().filename("x").write(Vec::new(), flate2::Compression::fast());
    e.write_all(d).unwrap();
    e.finish().unwrap()
}
fn zst(d: &[u8]) -> Vec<u8> {
    let mut e = zstd::stream::write::Encoder::new(Vec::new(), 1).unwrap();
    e.include_checksum(true).unwrap();
    e.write_all(d).unwrap();
    e.finish().unwrap()
}
/// Writes `name.aa`, `name.ab` …
fn split(t: &Tmp, name: &str, data: &[u8], size: usize) {
    for (i, p) in data.chunks(size).enumerate() {
        t.write(&format!("{name}.{}{}", (b'a' + (i / 26) as u8) as char, (b'a' + (i % 26) as u8) as char), p);
    }
}

fn whole(path: &str) -> Vec<u8> {
    read_image(path, None)
}
fn verify(path: &str) -> Answer {
    let a = ask("image_verify", json!({"image": {"path": path}}));
    a.done();
    a
}
/// All tests that each good image must pass.
fn good(t: &Tmp, path: &str, format: &str, disk: &[u8]) -> Value {
    assert!(whole(path) == disk, "{path}: other bytes");
    let image = open(&Spec { path: path.into(), format: None, password: None }, false).unwrap();
    let mut rng = Rng(disk.len() as u64 | 1);
    for _ in 0..40 {
        let n = 1 + rng.below(300_000.min(disk.len() as u64)) as usize;
        let at = rng.below((disk.len() - n) as u64 + 1);
        let mut b = vec![1; n];
        image.read_at(at, &mut b).unwrap();
        assert!(b == disk[at as usize..][..n], "{path}: other bytes at {at}");
        if image.hole(at, n as u64).is_some() {
            assert!(b.iter().all(|b| *b == 0));
        }
    }
    let info = ask("image_info", json!({"image": {"path": path}}));
    assert_eq!((info.done()["format"].as_str(), info.done()["size"].as_u64()), (Some(format), Some(disk.len() as u64)));
    let v = verify(path);
    assert_eq!((v.done()["result"].as_str(), v.done()["bad"].as_u64()), (Some("ok"), Some(0)), "{path}: {:?}", v.rows);
    let target = t.path("converted.cqimg");
    ask("image_make", json!({"source": {"path": path}, "target": {"path": target}, "mode": "all"})).done();
    assert!(whole(&target) == disk, "{path}: the conversion is wrong");
    std::fs::remove_file(target).unwrap();
    info.last
}
fn extract(t: &Tmp, path: &str, part: u32, image: &common::Image) {
    let out = t.path(&format!("out{part}"));
    std::fs::create_dir(&out).unwrap();
    let a = ask("image_extract", json!({"image": {"path": path}, "part": part, "items": ["/"], "folder": out}));
    assert_eq!(a.done()["failed"], 0, "{:?}", a.rows);
    for (name, data) in image.files.iter().filter(|f| !f.0.rsplit('/').next().unwrap().contains(':') && f.0 != "/link") {
        assert!(std::fs::read(Path::new(&out).join(name.trim_start_matches('/'))).unwrap() == *data, "{name}");
    }
    std::fs::remove_dir_all(out).unwrap();
}

fn ntfs_disk() -> Vec<u8> {
    let volume = ntfs::build().data;
    let mut d = vec![0; MIB];
    common::parts::mbr_entry(&mut d, 446, 0, 0x07, 2048, (volume.len() / 512) as u32);
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    d.extend(volume);
    d.resize(d.len() + 3 * MIB + 512 * 7, 0);
    d
}

#[test]
fn vdi_disks() {
    let t = Tmp::new();
    let disk = ntfs_disk();
    for fixed in [false, true] {
        let data = vdi(&disk, fixed);
        let p = t.write("a.vdi", &data);
        let info = good(&t, &p, "vdi", &disk);
        assert_eq!(info["kind"], if fixed { "fixed" } else { "dynamic" });
        extract(&t, &p, 1, &ntfs::build());
        // a disk with a parent, and blocks outside the file
        let mut d = data.clone();
        p32(&mut d, 0x4C, 4);
        assert_eq!(ask("image_info", json!({"image": {"path": t.write("b.vdi", &d)}})).code(), "unsupported");
        let mut d = data.clone();
        p32(&mut d, MIB, 5000);
        assert_eq!(ask("image_info", json!({"image": {"path": t.write("b.vdi", &d)}})).code(), "damaged");
        let p = t.write("b.vdi", &data[..data.len() - 5000]);
        assert_eq!(verify(&p).done()["result"], "damaged");
    }
}

#[test]
fn ewf_disks() {
    let mut disk = ntfs_disk();
    let noise = common::content(5, 700_000);
    let end = disk.len();
    disk[end - 700_000..].copy_from_slice(&noise);
    for (sectors, per, old, md5) in [(64, 1 << 20, false, true), (64, 7, false, true), (64, 60, true, true), (128, 40, false, false), (1, 5000, false, true)] {
        let t = Tmp::new();
        let files = ewf(&disk, sectors, per, old, md5);
        let name = |i: usize| t.path(&format!("disk.E{:02}", i + 1));
        assert!(files.len() < 99);
        files.iter().enumerate().for_each(|(i, f)| std::fs::write(name(i), f).unwrap());
        let info = good(&t, &name(0), "ewf", &disk);
        assert_eq!((info["parts"].as_u64(), info["meta"]["md5"].is_string()), (Some(files.len() as u64), md5));
        extract(&t, &name(0), 1, &ntfs::build());
        // a changed byte in each file is found
        let mut rng = Rng(3);
        for (i, f) in files.iter().enumerate().take(12) {
            // the second table has no use when the first one is right, and the text sections have no checksum of their own
            let data = f.windows(8).position(|w| w == b"sectors\0" || w == b"table\0\0\0").unwrap();
            for _ in 0..6 {
                let end = f.windows(7).position(|w| w == b"table2\0").unwrap_or(f.len() - 76);
                let mut d = f.clone();
                d[data + rng.below((end - data) as u64) as usize] ^= 0x10;
                std::fs::write(name(i), &d).unwrap();
                let a = ask("image_verify", json!({"image": {"path": name(0)}}));
                // the second table takes the place of a damaged one, and the end of a zlib stream has bits without a use:
                // then all bytes are right
                let right = a.last["result"] == "ok" && whole(&name(0)) == disk;
                assert!(right || a.last["result"] == "damaged" || a.last["code"] == "damaged", "{}", a.last);
            }
            std::fs::write(name(i), f).unwrap();
        }
        if files.len() > 1 {
            // any file of the image opens it, and a missing one is an error with its name
            assert!(whole(&name(1)) == disk);
            std::fs::remove_file(name(1)).unwrap();
            let a = ask("image_info", json!({"image": {"path": name(0)}}));
            assert_eq!(a.code(), "damaged");
            assert!(a.last["message"].as_str().unwrap().contains("disk.E02"), "{}", a.last);
        }
    }
    // right chunks and another MD5: only the check of the whole disk sees it
    let t = Tmp::new();
    let mut f = ewf(&disk, 64, 1 << 20, false, true).remove(0);
    let at = f.windows(5).position(|w| w == b"hash\0").unwrap() + 76;
    f[at] ^= 1;
    let sum = adler(&f[at..at + 32]);
    put(&mut f, at + 32, &sum);
    let a = verify(&t.write("x.E01", &f));
    assert_eq!((a.done()["result"].as_str(), a.done()["md5"].as_bool(), a.rows.len()), (Some("damaged"), Some(false), 1));
}

#[test]
fn partclone_volumes() {
    let t = Tmp::new();
    let volumes = [("ntfs", ntfs::build(), 4096), ("fat16", fat::build(16), 512), ("fat32", fat::build(32), 512), ("exfat", exfat::build(), 1024), ("ext", ext::build(), 1024)];
    let sums = [Sum::Old(4), Sum::Old(8), Sum::None, Sum::Crc(256), Sum::Crc(1), Sum::Long(7), Sum::Xxh64(64), Sum::Xxh128(100)];
    for (i, sum) in sums.into_iter().enumerate() {
        for (k, (name, image, block)) in volumes.iter().enumerate() {
            // all kinds of files, but not each one with each volume
            let mut disk = image.data.clone();
            let whole_blocks = disk.len() / block * block;
            disk[whole_blocks..].fill(0);
            let data = partclone(&disk, *block, sum);
            let file = format!("{name}{i}.{name}-ptcl-img");
            let path = match (i + k) % 5 {
                0 => t.write(&file, &data),
                1 => t.write(&format!("{file}.gz"), &gzip(&data)),
                2 => t.write(&format!("{file}.zst"), &zst(&data)),
                3 => {
                    let z = gzip(&data);
                    split(&t, &format!("{file}.gz"), &z, z.len() / 5 + 1);
                    t.path(&format!("{file}.gz.ab"))
                }
                _ => {
                    // two members, and two frames
                    let half = data.len() / 2;
                    let z = if i % 2 == 0 { [gzip(&data[..half]), gzip(&data[half..])] } else { [zst(&data[..half]), zst(&data[half..])] }.concat();
                    split(&t, &format!("{file}.gz"), &z, z.len() / 30 + 1);
                    t.path(&format!("{file}.gz.aa"))
                }
            };
            good(&t, &path, "partclone", &disk);
            extract(&t, &path, 0, image);
        }
    }
}

#[test]
fn a_changed_byte_in_a_partclone_image() {
    let t = Tmp::new();
    let volume = ntfs::build().data;
    let mut rng = Rng(8);
    let blocks = volume.len() / 4096;
    for sum in [Sum::Old(4), Sum::Crc(256), Sum::Long(16), Sum::Xxh64(9), Sum::Xxh128(256), Sum::None] {
        let data = partclone(&volume, 4096, sum);
        for _ in 0..12 {
            let mut d = data.clone();
            // the start of a block: the old checksum knows only this byte
            let start = if let Sum::Old(_) = sum { 4160 + blocks + 8 } else { 114 + blocks.div_ceil(8) };
            let at = match sum {
                Sum::Old(_) => start + rng.below(((d.len() - start) / 4100) as u64) as usize * 4100,
                _ => rng.below(d.len() as u64) as usize,
            };
            d[at] ^= 4;
            let path = if sum == Sum::None { t.write("a.gz", &gzip(&d)) } else { t.write("a.img", &d) };
            if sum == Sum::None {
                // only the checksum of the packing protects the data
                let mut z = std::fs::read(&path).unwrap();
                let n = z.len();
                z[n - 8] ^= 1;
                std::fs::write(&path, z).unwrap();
            }
            let a = ask("image_verify", json!({"image": {"path": path, "format": "partclone"}}));
            assert!(a.last["code"] == "damaged" || a.last["code"] == "unsupported" || a.last["result"] == "damaged", "{sum:?} at {at}: {}", a.last);
        }
        for cut in [1, 5000, data.len() / 2] {
            let path = t.write("a.zst", &zst(&data)[..]);
            let z = std::fs::read(&path).unwrap();
            std::fs::write(&path, &z[..z.len() - cut.min(z.len() / 2)]).unwrap();
            let a = ask("image_verify", json!({"image": {"path": path, "format": "partclone"}}));
            assert!(a.last["code"] == "damaged" || a.last["result"] == "damaged", "{}", a.last);
        }
    }
}

fn sf(disk: &str, label: &str, rows: &[(&str, usize, usize, &str)]) -> String {
    let mut s = format!("label: {label}\nlabel-id: 0x12345678\ndevice: /dev/{disk}\nunit: sectors\nsector-size: 512\n\n");
    for (name, start, size, kind) in rows {
        s += &format!("/dev/{name} : start={start:>12}, size={size:>12}, type={kind}\n");
    }
    s
}

/// A disk with primary and logical partitions, and its folder.
fn mbr_folder(t: &Tmp) -> Vec<u8> {
    let (n, e, f) = (ntfs::build().data, ext::build().data, fat::build(16).data);
    let (ns, es, fs) = (n.len() / 512, e.len() / 512, f.len() / 512);
    let ext_start = 2048 + ns + 1024;
    let first = ext_start + 2048;
    let second = first + es + 2048;
    let swap = second + fs;
    let total = swap + 4096 + 777;
    let mut d = vec![0; total * 512];
    common::parts::mbr_entry(&mut d, 446, 0x80, 0x07, 2048, ns as u32);
    common::parts::mbr_entry(&mut d, 462, 0, 0x05, ext_start as u32, (swap - ext_start) as u32);
    common::parts::mbr_entry(&mut d, 478, 0, 0x82, swap as u32, 4096);
    d[440..444].copy_from_slice(b"disk");
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    d[512..512 + 3000].copy_from_slice(&common::content(77, 3000));
    let ebr = |d: &mut [u8], at: usize, rel: usize, len: usize, kind: u8, next: Option<(usize, usize)>| {
        let s = &mut d[at * 512..(at + 1) * 512];
        common::parts::mbr_entry(s, 446, 0, kind, rel as u32, len as u32);
        if let Some((a, n)) = next {
            common::parts::mbr_entry(s, 462, 0, 5, (a - ext_start) as u32, n as u32);
        }
        s[510..512].copy_from_slice(&[0x55, 0xAA]);
    };
    ebr(&mut d, ext_start, 2048, es, 0x83, Some((second - 2048, fs + 2048)));
    ebr(&mut d, second - 2048, 2048, fs, 0x06, None);
    put(&mut d, 2048 * 512, &n);
    put(&mut d, first * 512, &e);
    put(&mut d, second * 512, &f);
    t.write("sda-pt.sf", sf("sda", "dos", &[("sda1", 2048, ns, "7, bootable"), ("sda2", ext_start, swap - ext_start, "5"), ("sda3", swap, 4096, "82"), ("sda5", first, es, "83"), ("sda6", second, fs, "6")]).as_bytes());
    t.write("sda-pt.parted", format!("Model: ATA X (scsi)\nDisk /dev/sda: {total}s\nSector size (logical/physical): 512B/4096B\n").as_bytes());
    t.write("sda-mbr", &d[..512]);
    t.write("sda-hidden-data-after-mbr", &d[512..2048 * 512]);
    t.write("parts", b"sda1 sda5 sda6\n");
    t.write("disk", b"sda\n");
    t.write("swappt-sda3.info", b"UUID=\"1\"\n");
    let z = zst(&partclone(&n, 4096, Sum::Crc(256)));
    split(t, "sda1.ntfs-ptcl-img.zst", &z, z.len() / 3 + 1);
    t.write("sda5.ext4-ptcl-img.gz", &gzip(&partclone(&e, 1024, Sum::Old(4))));
    split(t, "sda6.dd-ptcl-img.gz", &gzip(&f), 1 << 16);
    d
}

/// EBR sectors have other bytes for the old CHS values, so the comparison leaves them out.
fn without_ebr(d: &[u8]) -> Vec<u8> {
    let mut d = d.to_vec();
    for s in d.chunks_mut(512).skip(2048) {
        if s[510..] == [0x55, 0xAA] && s[..446].iter().all(|b| *b == 0) {
            for e in [446, 462] {
                s[e + 1..e + 4].fill(0);
                s[e + 5..e + 8].fill(0);
            }
        }
    }
    d
}

#[test]
fn a_folder_of_clonezilla_with_an_mbr() {
    let t = Tmp::new();
    std::fs::create_dir(t.path("image")).unwrap();
    let f = Tmp(t.0.join("image"));
    let disk = mbr_folder(&f);
    let path = t.path("image");
    let have = whole(&path);
    assert!(without_ebr(&have) == without_ebr(&disk), "other bytes");
    let info = good(&t, &path, "clonezilla", &have);
    assert_eq!((info["style"].as_str(), info["meta"]["without"].clone(), info["meta"]["name"].as_str()), (Some("mbr"), json!([]), Some("sda")));
    for (part, image) in [(1, ntfs::build()), (5, ext::build()), (6, fat::build(16))] {
        extract(&t, &path, part, &image);
    }
    // the file of the disk opens the same image
    assert!(whole(&f.path("sda-pt.sf")) == have);
    // a partition without its image is an error at its place and not zeros
    std::fs::remove_file(f.path("sda5.ext4-ptcl-img.gz")).unwrap();
    let info = ask("image_info", json!({"image": {"path": path}}));
    assert_eq!(info.done()["meta"]["without"][0]["name"], "sda5");
    assert_eq!(verify(&path).done()["result"], "damaged");
    let r = ask("image_make", json!({"source": {"path": path}, "target": {"path": t.path("b.cqimg")}, "mode": "all"}));
    assert_eq!(r.last["event"], "error", "{}", r.last);
    extract(&t, &path, 6, &fat::build(16));
    // a missing part of a split file
    let parts: Vec<String> = f.names().into_iter().filter(|n| n.starts_with("sda1.")).collect();
    std::fs::remove_file(f.path(&parts[1])).unwrap();
    assert_eq!(ask("image_info", json!({"image": {"path": path}})).code(), "damaged");
    // two disks
    f.write("sdb-pt.sf", b"");
    let a = ask("image_info", json!({"image": {"path": path}}));
    assert_eq!(a.code(), "choose");
    assert!(a.last["message"].as_str().unwrap().contains("sdb-pt.sf"));
}

#[test]
fn a_folder_of_clonezilla_with_a_gpt() {
    let t = Tmp::new();
    let n = ntfs::build().data;
    let ns = n.len() / 512;
    let mut d = common::parts::gpt(2048 + ns + 2048, 512, &[(2048, 2048 + ns as u64 - 1, "Data")]);
    put(&mut d, 2048 * 512, &n);
    let total = d.len() / 512;
    std::fs::create_dir(t.path("image")).unwrap();
    let f = Tmp(t.0.join("image"));
    f.write("nvme0n1-pt.sf", sf("nvme0n1", "gpt", &[("nvme0n1p1", 2048, ns, "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, uuid=0")]).as_bytes());
    f.write("nvme0n1-mbr", &d[..512]);
    f.write("nvme0n1-gpt-1st", &d[..34 * 512]);
    f.write("nvme0n1-gpt-2nd", &d[(total - 33) * 512..]);
    f.write("parts", b"nvme0n1p1\n");
    split(&f, "nvme0n1p1.ntfs-ptcl-img.gz", &gzip(&partclone(&n, 4096, Sum::Crc(256))), 1 << 18);
    let path = t.path("image");
    let info = good(&t, &path, "clonezilla", &d);
    assert_eq!(info["style"], "gpt");
    extract(&t, &path, 1, &ntfs::build());
}

/// No reader can panic, and each EWF byte is right or an error.
#[test]
fn damaged_and_hostile_files() {
    let t = Tmp::new();
    let disk = ntfs_disk();
    let volume = fat::build(16).data;
    let samples = [
        ("a.vdi", vdi(&disk, false), None),
        ("a.E01", ewf(&disk, 64, 1 << 20, false, true).remove(0), Some(&disk)),
        ("b.E01", ewf(&disk, 64, 1 << 20, true, true).remove(0), Some(&disk)),
        ("v1.img", partclone(&volume, 512, Sum::Old(4)), None),
        ("v2.img", partclone(&volume, 512, Sum::Crc(64)), None),
        ("v2.gz", gzip(&partclone(&volume, 512, Sum::None)), None),
        ("v2.zst", zst(&partclone(&volume, 512, Sum::Xxh64(64))), None),
    ];
    let mut rng = Rng(2024);
    for (name, data, good) in &samples {
        for round in 0..400 {
            let mut d = data.clone();
            if rng.below(10) == 0 {
                d.truncate(rng.below(d.len() as u64) as usize);
            }
            for _ in 0..1 + rng.below(4) {
                let area = [600, 4200, MIB as u64 + 64, u64::MAX][rng.below(4) as usize].min(d.len() as u64);
                let at = rng.below(area) as usize;
                let (value, many) = ([0, 1, 0xFF, 0x80, rng.next() as u8][rng.below(5) as usize], [1, 2, 4, 8][rng.below(4) as usize]);
                d.iter_mut().skip(at).take(many).for_each(|b| *b = value);
            }
            // half of the headers get right checksums, so the numbers reach the reader
            let forged = round % 2 == 0;
            if forged && name.starts_with("v2.img") && d.len() > 110 {
                let c = crc(!0, &d[..106]);
                p32(&mut d, 106, c);
            }
            if forged && name.ends_with("E01") {
                let mut at = 13;
                while at + 76 <= d.len() {
                    let c = adler(&d[at..at + 72]);
                    put(&mut d, at + 72, &c);
                    if d[at..].starts_with(b"volume") {
                        let n = if name.starts_with('b') { 90 } else { 1048 };
                        if at + 80 + n < d.len() {
                            let c = adler(&d[at + 76..at + 76 + n]);
                            put(&mut d, at + 76 + n, &c);
                        }
                    }
                    let next = d[at + 16..at + 24].try_into().map(u64::from_le_bytes).unwrap() as usize;
                    if next <= at {
                        break;
                    }
                    at = next;
                }
            }
            let path = t.write(name, &d);
            let Ok(image) = open(&Spec { path: path.into(), format: None, password: None }, false) else { continue };
            let size = image.size();
            let mut b = vec![0; 100_000.min(size as usize)];
            for i in 0..5 {
                let at = if i == 0 { 0 } else { rng.below(size - b.len() as u64 + 1) };
                let _ = image.hole(at, b.len() as u64);
                if image.read_at(at, &mut b).is_ok() && !forged {
                    if let Some(g) = good {
                        assert!(b == g[at as usize..][..b.len()], "{name}: wrong bytes without an error at {at}");
                    }
                }
            }
        }
    }
    // the text files of a folder
    std::fs::create_dir(t.path("image")).unwrap();
    let f = Tmp(t.0.join("image"));
    mbr_folder(&f);
    for name in ["sda-pt.sf", "sda-pt.parted", "sda-mbr"] {
        let data = std::fs::read(f.path(name)).unwrap();
        for _ in 0..60 {
            let mut d = data.clone();
            for _ in 0..1 + rng.below(3) {
                let at = rng.below(d.len() as u64) as usize;
                d[at] = b"0123456789 ,=:s\n"[rng.below(16) as usize];
            }
            f.write(name, &d);
            if let Ok(i) = open(&Spec { path: t.path("image").into(), format: None, password: None }, false) {
                let mut b = vec![0; 100_000];
                for _ in 0..3 {
                    let at = rng.below(i.size().saturating_sub(100_000));
                    let _ = (i.hole(at, 100_000), i.read_at(at, &mut b));
                }
            }
        }
        f.write(name, &data);
    }
}
