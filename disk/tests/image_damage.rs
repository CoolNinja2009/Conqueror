//! Damaged and hostile files, stops and errors. No reader can panic, and a cqimg image never gives wrong data.
mod common;
mod image_common;

use std::alloc::{GlobalAlloc, Layout, System};
use std::io::Read;
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};

use conqueror_disk::image::{open, Spec};
use image_common::*;
use serde_json::json;

/// Counts the memory in use, for the limit of the readers.
struct Counting;
static USED: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);
unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let now = USED.fetch_add(l.size(), Ordering::Relaxed) + l.size();
        PEAK.fetch_max(now, Ordering::Relaxed);
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        USED.fetch_sub(l.size(), Ordering::Relaxed);
        System.dealloc(p, l)
    }
}
#[global_allocator]
static A: Counting = Counting;

/// Opens the file and reads places of it. `good` is the disk that each byte must match when a read works.
fn probe(path: &Path, rng: &mut Rng, good: Option<&[u8]>) {
    let Ok(image) = open(&Spec { path: path.into(), format: None, password: None }, false) else { return };
    let size = image.size();
    if let Some(g) = good {
        assert_eq!(size, g.len() as u64, "a damaged header gave another size");
    }
    let mut piece = vec![0; 70_000];
    for i in 0..6 {
        let n = (1 + rng.below(piece.len() as u64)).min(size) as usize;
        if n == 0 {
            break;
        }
        // the start, the end and places between them
        let at = match i {
            0 => 0,
            1 => size - n as u64,
            _ => rng.below(size - n as u64 + 1),
        };
        let _ = image.hole(at, n as u64);
        if image.read_at(at, &mut piece[..n]).is_ok() {
            if let Some(g) = good {
                assert!(piece[..n] == g[at as usize..][..n], "wrong data without an error at {at}");
            }
        }
    }
}

fn damage(rng: &mut Rng, data: &[u8]) -> Vec<u8> {
    let mut d = data.to_vec();
    let len = d.len() as u64;
    match rng.below(8) {
        0 => d.truncate(rng.below(len) as usize),
        // numbers in the headers: large values, small values, one byte
        kind => {
            for _ in 0..1 + rng.below(8) {
                let near = if rng.below(3) == 0 { len } else { len.min(1 << [9, 11, 13, 16, 18][rng.below(5) as usize]) };
                let mut at = rng.below(near) as usize;
                if rng.below(4) == 0 {
                    at = d.len() - 1 - at.min(d.len() - 1).min(4095);
                }
                match kind % 4 {
                    0 => d[at] ^= 1 << rng.below(8),
                    1 => d[at] = rng.next() as u8,
                    2 => d[at..].iter_mut().take(8).for_each(|b| *b = 0xFF),
                    _ => d[at..].iter_mut().take(4).for_each(|b| *b = 0),
                }
            }
        }
    }
    d
}

fn unpack(name: &str) -> Vec<u8> {
    let gz = std::fs::File::open(format!("{}/tests/data/{name}.gz", env!("CARGO_MANIFEST_DIR"))).unwrap();
    let mut data = Vec::new();
    flate2::read::GzDecoder::new(gz).read_to_end(&mut data).unwrap();
    data
}

/// Small images of each format, with the disk when the reader must find each change.
fn samples(t: &Tmp) -> Vec<(String, Vec<u8>, Option<Vec<u8>>)> {
    let mut list = Vec::new();
    for name in ["fixed.vhd", "dynamic.vhd", "dynamic.vhdx", "sparse.vmdk", "stream.vmdk", "v3.qcow2", "zlib.qcow2", "zstd.qcow2", "flat.vmdk", "disk.img"] {
        list.push((name.to_string(), unpack(name), None));
    }
    // the extent of flat.vmdk
    t.write("flat-flat.vmdk", &unpack("disk.img"));
    let data = content(12, (2 << 20) + 3000);
    let raw = t.write("src.bin", &data);
    ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path("a.cqimg")}, "mode": "all"})).done();
    list.push(("a.cqimg".into(), std::fs::read(t.path("a.cqimg")).unwrap(), Some(data)));
    std::fs::create_dir(t.path("tree")).unwrap();
    t.write("tree/a file.txt", b"text");
    ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("d.iso")})).done();
    list.push(("d.iso".into(), std::fs::read(t.path("d.iso")).unwrap(), None));
    list
}

fn crc32c(data: &[u8]) -> u32 {
    !data.iter().fold(!0u32, |c, b| (0..8).fold(c ^ u32::from(*b), |c, _| (c >> 1) ^ (0x82F6_3B78 & (c & 1).wrapping_neg())))
}

/// Writes the checksum of the range `at..at + len` into the 4 bytes at `field` of it.
fn sum(d: &mut [u8], at: usize, len: usize, field: usize, big: bool, f: fn(&[u8]) -> u32) {
    let Some(r) = d.get_mut(at..at + len) else { return };
    r[field..field + 4].fill(0);
    let v = f(r);
    r[field..field + 4].copy_from_slice(&if big { v.to_be_bytes() } else { v.to_le_bytes() });
}

/// Makes the checksums of the headers right again, so the numbers behind them reach the reader.
fn forge(name: &str, d: &mut [u8]) {
    let vhd: fn(&[u8]) -> u32 = |r| !r.iter().map(|b| u32::from(*b)).sum::<u32>();
    let len = d.len();
    if name.ends_with(".vhd") && len >= 512 {
        sum(d, len - 512, 512, 64, true, vhd);
        sum(d, 0, 512, 64, true, vhd);
        sum(d, 512, 1024, 36, true, vhd);
    }
    if name.ends_with(".vhdx") {
        for (at, n) in [(64 << 10, 4096), (128 << 10, 4096), (192 << 10, 64 << 10), (256 << 10, 64 << 10)] {
            sum(d, at, n, 4, false, crc32c);
        }
    }
    if name.ends_with(".cqimg") && len >= 4608 {
        sum(d, 0, 4096, 4092, false, conqueror_disk::table::crc32);
        sum(d, len - 512, 512, 508, false, conqueror_disk::table::crc32);
    }
}

/// Numbers behind a right checksum: a reader can give other data, but it cannot panic or take much memory.
#[test]
fn hostile_headers_with_right_checksums() {
    let t = Tmp::new();
    let samples = samples(&t);
    let mut rng = Rng(1234);
    for (name, data, _) in samples.iter().filter(|s| s.0.ends_with("vhd") || s.0.ends_with("vhdx") || s.0.ends_with("cqimg")) {
        let path = t.path(&format!("y-{name}"));
        let until = std::time::Instant::now() + std::time::Duration::from_millis(500);
        let mut n = 0;
        while n < 600 && (n < 100 || std::time::Instant::now() < until) {
            let mut d = data.clone();
            let len = d.len();
            // the places of the headers and tables
            let areas: &[(usize, usize)] = if name.ends_with("vhdx") {
                &[(64 << 10, 80), (192 << 10, 80), (256 << 10, 80), (2 << 20, 256), ((2 << 20) + (64 << 10), 64), (3 << 20, 64)]
            } else if name.ends_with("vhd") {
                &[(0, 85), (512, 64), (1536, 64), (usize::MAX, 85)]
            } else {
                &[(0, 120), (usize::MAX, 112)]
            };
            for _ in 0..1 + rng.below(4) {
                let (start, size) = areas[rng.below(areas.len() as u64) as usize];
                let start = if start == usize::MAX { len.saturating_sub(512) } else { start };
                let at = start + rng.below(size as u64) as usize;
                let value = [0, 1, 0xFF, 0x80, rng.next() as u8][rng.below(5) as usize];
                let many = [1, 2, 4, 8][rng.below(4) as usize];
                d.iter_mut().skip(at).take(many).for_each(|b| *b = value);
            }
            forge(name, &mut d);
            std::fs::write(&path, d).unwrap();
            probe(Path::new(&path), &mut rng, None);
            n += 1;
        }
    }
    assert!(PEAK.load(Ordering::Relaxed) < 600 << 20);
}

#[test]
fn damaged_files_of_each_format() {
    let t = Tmp::new();
    let samples = samples(&t);
    let base = USED.load(Ordering::Relaxed);
    let start = std::time::Instant::now();
    let mut rng = Rng(99);
    let mut cases = 0;
    // a fixed time for each format, at most 1000 cases
    for (name, data, good) in &samples {
        let path = t.path(&format!("x-{name}"));
        let until = std::time::Instant::now() + std::time::Duration::from_millis(800);
        let mut n = 0;
        while n < 1000 && (n < 200 || std::time::Instant::now() < until) {
            std::fs::write(&path, damage(&mut rng, data)).unwrap();
            probe(Path::new(&path), &mut rng, good.as_deref());
            n += 1;
        }
        cases += n;
    }
    let peak = PEAK.load(Ordering::Relaxed).saturating_sub(base);
    eprintln!("{cases} cases in {:?}, at most {} MiB", start.elapsed(), peak >> 20);
    assert!(peak < 400 << 20, "{peak}");
}

#[test]
fn damaged_files_of_the_file_systems() {
    use conqueror_disk::image::browse;
    let t = Tmp::new();
    let mut disc = None;
    std::fs::create_dir(t.path("tree")).unwrap();
    t.write("tree/a file.txt", b"text");
    ask("iso_make", json!({"folder": t.path("tree"), "path": t.path("d.iso")})).done();
    disc.replace(std::fs::read(t.path("d.iso")).unwrap());
    let images = [common::ntfs::build().data, common::fat::build(16).data, common::exfat::build().data, common::ext::build().data, disc.unwrap()];
    let _ = browse::safe_name("x");
    let start = std::time::Instant::now();
    let mut rng = Rng(5);
    let out = t.path("out");
    for (i, data) in images.iter().enumerate() {
        let path = t.path(&format!("fs{i}.img"));
        for n in 0..60 {
            std::fs::write(&path, damage(&mut rng, data)).unwrap();
            let spec = json!({"path": path, "format": "raw"});
            let _ = ask("image_list", json!({"image": spec, "part": 0, "folder": ""}));
            if n % 4 == 0 {
                let _ = std::fs::remove_dir_all(&out);
                std::fs::create_dir(&out).unwrap();
                let _ = ask("image_extract", json!({"image": spec, "part": 0, "items": ["/"], "folder": out}));
            }
        }
        eprintln!("fs {i}: {:?}", start.elapsed());
    }
}

#[test]
fn errors_of_a_cqimg_image() {
    let t = Tmp::new();
    let data = content(13, 5 << 20);
    let raw = t.write("src.bin", &data);
    let make = |name: &str, password: Option<&str>, part: u64| {
        ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path(name), "password": password, "part_size": part, "level": 0}, "mode": "all"})).done();
    };
    let verify = |name: &str, password: Option<&str>| ask("image_verify", json!({"image": {"path": t.path(name), "password": password}}));
    make("a.cqimg", Some("right"), 0);
    assert_eq!(verify("a.cqimg", Some("wrong")).code(), "password");
    assert_eq!(verify("a.cqimg", None).code(), "password");
    assert_eq!(verify("a.cqimg", Some("right")).done()["result"], "ok");

    // a part that is not there, and a part of another image
    make("p.cqimg", None, 1 << 20);
    make("q.cqimg", None, 1 << 20);
    std::fs::rename(t.path("p.cqimg.002"), t.path("kept")).unwrap();
    assert_eq!(verify("p.cqimg", None).code(), "damaged");
    std::fs::copy(t.path("q.cqimg.002"), t.path("p.cqimg.002")).unwrap();
    let a = verify("p.cqimg", None);
    // the parts have no name of their own: the block hashes find the content of another image
    assert!(a.last["event"] == "error" || a.done()["result"] == "ok", "{}", a.last);
    std::fs::rename(t.path("kept"), t.path("p.cqimg.002")).unwrap();
    std::fs::rename(t.path("p.cqimg.002"), t.path("tmp")).unwrap();
    std::fs::rename(t.path("p.cqimg.003"), t.path("p.cqimg.002")).unwrap();
    std::fs::rename(t.path("tmp"), t.path("p.cqimg.003")).unwrap();
    let a = verify("p.cqimg", None);
    assert!(a.last["event"] == "error" || a.done()["result"] != "ok", "exchanged parts: {}", a.last);

    // a block at the place of another: the blocks of noise have the same length
    let noise: Vec<u8> = {
        let mut r = Rng(14);
        (0..3 << 20).map(|_| r.next() as u8).collect()
    };
    t.write("src.bin", &noise);
    for password in [None, Some("pw")] {
        let name = if password.is_some() { "m.cqimg" } else { "n.cqimg" };
        make(name, password, 0);
        let mut d = std::fs::read(t.path(name)).unwrap();
        let length = (d.len() - 4096) / 3 - 2000;
        let step = (1 << 20) + if password.is_some() { 16 } else { 0 };
        let (a, b) = d[4096..].split_at_mut(step);
        a[..length.min(step)].swap_with_slice(&mut b[..length.min(step)]);
        std::fs::write(t.path(name), d).unwrap();
        let a = verify(name, password);
        assert_eq!(a.done()["result"], "damaged", "{name}");
        assert_eq!(a.done()["bad"], 2, "{name}");
        let back = ask("image_make", json!({"source": {"path": t.path(name), "password": password}, "target": {"path": t.path("back.img")}, "mode": "all"}));
        assert_eq!(back.code(), "damaged");
        assert!(!t.names().iter().any(|n| n.starts_with("back")), "{:?}", t.names());
    }
}

#[test]
fn a_stop_leaves_no_file() {
    let t = Tmp::new();
    let raw = t.write("src.bin", &content(15, 48 << 20));
    let mut rng = Rng(3);
    for (n, name) in ["a.cqimg", "a.vhd", "a.vhdx", "a.img"].iter().cycle().take(24).enumerate() {
        let s = Server::start(true);
        s.send(json!({"v": 1, "id": 1, "req": "read", "op": "image_make", "args": {"source": disk(&raw, 512), "target": {"path": t.path(name), "part_size": if n % 8 == 0 { 3u64 << 20 } else { 0 }, "level": 1}, "mode": "all"}}));
        std::thread::sleep(std::time::Duration::from_millis(rng.below(90)));
        s.send(json!({"v": 1, "id": 1, "req": "read_stop"}));
        loop {
            let e = s.events.recv().unwrap();
            match e["event"].as_str().unwrap() {
                "stopped" => {
                    assert_eq!(t.names(), ["src.bin"], "{name}");
                    break;
                }
                "done" => {
                    for f in t.names() {
                        assert!(!f.ends_with(".part"), "{f}");
                        if f != "src.bin" {
                            std::fs::remove_file(t.path(&f)).unwrap();
                        }
                    }
                    break;
                }
                "error" => panic!("{e}"),
                _ => {}
            }
        }
    }
    // the input ends while a job runs: the same as a stop
    let s = Server::start(true);
    s.send(json!({"v": 1, "id": 1, "req": "read", "op": "image_make", "args": {"source": disk(&raw, 512), "target": {"path": t.path("b.cqimg"), "level": 19}, "mode": "all"}}));
    drop(s);
    assert!(!t.names().iter().any(|f| f.ends_with(".part")), "{:?}", t.names());
}

#[test]
fn an_old_part_file_and_a_target_are_not_touched() {
    let t = Tmp::new();
    let raw = t.write("src.bin", &content(16, 3 << 20));
    for name in ["a.cqimg.part", "b.vhd", "c.cqimg.002"] {
        t.write(name, b"mine");
    }
    let make = |name: &str, part: u64| ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path(name), "part_size": part, "level": 0}, "mode": "all"}));
    let a = make("a.cqimg", 0);
    assert_eq!(a.code(), "exists", "a.cqimg: {}", a.last);
    let a = make("b.vhd", 0);
    assert_eq!(a.code(), "exists", "b.vhd: {}", a.last);
    let a = make("c.cqimg", 1 << 20);
    assert_eq!(a.code(), "exists", "c.cqimg: {}", a.last);
    let a = ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": raw, "format": "raw"}, "mode": "all"}));
    assert_eq!(a.code(), "exists", "src.bin: {}", a.last);
    assert_eq!(t.names(), ["a.cqimg.part", "b.vhd", "c.cqimg.002", "src.bin"]);
    for name in ["a.cqimg.part", "b.vhd", "c.cqimg.002"] {
        assert_eq!(std::fs::read(t.path(name)).unwrap(), b"mine");
    }
}

#[test]
fn a_target_that_is_too_small() {
    let t = Tmp::new();
    // a sparse file of 1 TiB as the disk: no test machine has a free TiB in its temporary folder
    let raw = t.path("huge.bin");
    let f = std::fs::File::create(&raw).unwrap();
    #[cfg(windows)]
    {
        let ok = std::process::Command::new("fsutil").args(["sparse", "setflag", &raw]).output().is_ok_and(|o| o.status.success());
        assert!(ok);
    }
    f.set_len(1 << 40).unwrap();
    drop(f);
    let a = ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path("a.img")}, "mode": "all"}));
    assert_eq!(a.code(), "no_space", "{}", a.last);
    let a = ask("vdisk_new", json!({"path": t.path("v.vhdx"), "format": "vhdx", "kind": "fixed", "size": 1u64 << 42}));
    assert_eq!(a.code(), "no_space");
    assert_eq!(t.names(), ["huge.bin"]);
}

/// A part of an older image would count as a part of the new one, so the new image could not open.
#[test]
fn a_part_of_an_old_image_stops_a_new_one() {
    let t = Tmp::new();
    let raw = t.write("src.bin", &(0..3u32 << 18).flat_map(u32::to_le_bytes).collect::<Vec<u8>>());
    for (name, part) in [("a.cqimg.002", 0u64), ("a.cqimg.004", 1 << 20)] {
        t.write(name, b"old");
        let make = || ask("image_make", json!({"source": disk(&raw, 512), "target": {"path": t.path("a.cqimg"), "part_size": part, "level": 0}, "mode": "all"}));
        let first = make();
        if first.last["event"] == "done" {
            // more parts than the old number is good too
            panic!("{name}: {}", first.last);
        }
        assert_eq!(first.code(), "exists", "{name}");
        assert_eq!(t.names(), [name, "src.bin"]);
        std::fs::remove_file(t.path(name)).unwrap();
        make().done();
        ask("image_verify", json!({"image": {"path": t.path("a.cqimg")}})).done();
        for n in t.names().iter().filter(|n| n.starts_with("a.cqimg")) {
            std::fs::remove_file(t.path(n)).unwrap();
        }
    }
}
