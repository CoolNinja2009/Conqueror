//! The reads of start media: discs with UDF, Windows images, packed images, and the answer if a disk can start.
use std::sync::Arc;

use conqueror_disk::dev::{Dev, MemDev};
use conqueror_disk::image::udf;
use conqueror_disk::media::stream::{fill, Pack, Stream};
use conqueror_disk::media::{self, unpack, wim};
use serde_json::{json, Value};

mod common;
mod media_common;
use media_common::*;

fn dev(d: Vec<u8>) -> Arc<dyn Dev> {
    Arc::new(MemDev(d, 512))
}

#[test]
fn chunks_that_windows_packed() {
    let plain = data("media_plain.bin");
    for (name, window) in [("media_lzx15.bin", 1 << 15), ("media_lzx21.bin", 1 << 21)] {
        let mut out = vec![0; plain.len()];
        assert!(unpack::lzx(&data(name), &mut out, window, true).is_some(), "{name}");
        assert!(out == plain, "{name}");
    }
    let mut out = vec![0; plain.len()];
    assert!(unpack::xpress(&data("media_xpress.bin"), &mut out).is_some());
    assert!(out == plain);
    // the form of a WIM: the same codes, without the header of a CAB file
    let plain = data("media_plain2.bin");
    assert!(unpack::lzx(&data("media_wim.lzx"), &mut out, 32768, false).is_some());
    assert!(out == plain);
}

#[test]
fn damaged_chunks_give_no_panic() {
    let mut rng = common::Rng(4);
    for (name, kind) in [("media_xpress.bin", 0), ("media_wim.lzx", 1), ("media_lzx21.bin", 2)] {
        let good = data(name);
        let mut wrong = 0;
        for _ in 0..1500 {
            let mut d = good.clone();
            for _ in 0..1 + rng.below(4) {
                let at = rng.below(d.len() as u64) as usize;
                d[at] = rng.next() as u8;
            }
            d.truncate(rng.below(d.len() as u64 * 2) as usize);
            let mut out = vec![0; 32768];
            wrong += u32::from(match kind {
                0 => unpack::xpress(&d, &mut out),
                1 => unpack::lzx(&d, &mut out, 32768, false),
                _ => unpack::lzx(&d, &mut out, 1 << 21, true),
            }
            .is_none());
        }
        assert!(wrong > 500, "{name} {wrong}");
    }
}

fn udf_files(d: Vec<u8>) -> (Vec<(String, Vec<u8>)>, String) {
    let d = dev(d);
    let disc = udf::read(&*d, &mut || Ok(())).unwrap();
    let mut list: Vec<(String, Vec<u8>)> = disc
        .entries
        .iter()
        .filter(|e| !e.folder)
        .map(|e| {
            let v = wim::View { dev: d.clone(), file: e.clone() };
            let mut b = vec![0; e.size as usize];
            v.read_at(0, &mut b).unwrap();
            assert!(e.modified.is_some_and(|t| t > 1_700_000_000), "{e:?}");
            (e.path.clone(), b)
        })
        .collect();
    list.sort();
    (list, disc.label)
}

#[test]
fn discs_that_windows_made_with_udf() {
    // UDF 1.02 next to ISO 9660, and UDF 2.50 with a metadata partition
    for name in ["media_udf102.iso", "media_udf250.iso"] {
        let (files, label) = udf_files(data(name));
        assert_eq!(label, "TEST_DISC");
        let get = |n: &str| &files.iter().find(|f| f.0 == n).unwrap_or_else(|| panic!("{n} in {:?}", files.iter().map(|f| &f.0).collect::<Vec<_>>())).1;
        assert!(*get("/sources/install.bin") == data("media_plain.bin"));
        assert_eq!(get("/efi/boot/bootx64.efi"), b"EFI file\n");
        assert_eq!(get("/A long name with unicode \u{e9}\u{4e16}.txt"), b"x");
        assert!(get("/empty.txt").is_empty());
        for i in 1..=60 {
            assert_eq!(get(&format!("/many/a file with a long name {i}.txt")), format!("file {i}\n").as_bytes());
        }
        assert_eq!(files.len(), 64);
    }
}

#[test]
fn damaged_udf_gives_no_panic() {
    let mut rng = common::Rng(8);
    for name in ["media_udf102.iso", "media_udf250.iso"] {
        let good = data(name);
        // the bytes that are not zero are the ones to change
        let used: Vec<usize> = good.iter().enumerate().filter(|b| *b.1 != 0).map(|b| b.0).collect();
        for _ in 0..60 {
            let mut d = good.clone();
            for _ in 0..40 {
                d[used[rng.below(used.len() as u64) as usize]] = rng.next() as u8;
            }
            let _ = udf::read_any(&MemDev(d, 512), &mut || Ok(()));
        }
    }
}

/// The bytes of a part of a split set.
fn bytes(part: &[wim::Seg], whole: &[u8]) -> Vec<u8> {
    part.iter()
        .flat_map(|s| match s {
            wim::Seg::Bytes(b) => b.to_vec(),
            wim::Seg::From(r) => whole[r.start as usize..r.end as usize].to_vec(),
        })
        .collect()
}

#[test]
fn a_split_set_has_all_resources() {
    let whole = windows_wim(12);
    let w = wim::open(&MemDev(whole.clone(), 1)).unwrap();
    assert_eq!((w.no_split(), w.images), (None, 2));
    for limit in [260_000, 400_000, 700_000, 10_000_000] {
        let parts = w.split(whole.len() as u64, limit).unwrap();
        let files: Vec<Vec<u8>> = parts.iter().map(|p| bytes(p, &whole)).collect();
        assert!(files.iter().all(|f| f.len() as u64 <= limit), "{limit}");
        assert_eq!(files.len() > 1, limit < 1_000_000);
        let read: Vec<wim::Wim> = files.iter().map(|f| wim::open(&MemDev(f.clone(), 1)).unwrap()).collect();
        wim::check_set(&w, &read).unwrap();
        // the metadata of the images are in the first part, in their order
        let meta: Vec<_> = read[0].entries.iter().filter(|e| e.res.flags & wim::METADATA != 0).map(|e| e.res.size).collect();
        assert_eq!(meta, [32768, 3000]);
        for (f, r) in files.iter().zip(&read) {
            for e in &r.entries {
                assert!(r.check(&MemDev(f.clone(), 1), e, &mut |_| Ok(())).unwrap());
            }
        }
        // one wrong byte in each resource, one after the other
        for e in &read[0].entries {
            let mut bad = files[0].clone();
            bad[(e.res.at + e.res.stored / 2) as usize] ^= 0x10;
            assert!(read[0].check(&MemDev(bad, 1), e, &mut |_| Ok(())).is_err());
        }
        if read.len() > 1 {
            let mut few = read;
            few.pop();
            assert!(wim::check_set(&w, &few).is_err());
        }
    }
    assert_eq!(w.split(whole.len() as u64, 90_000).err().unwrap().code, "too_large");
}

#[test]
fn an_image_that_can_t_be_split() {
    let good = windows_wim(1);
    let list = u64::from_le_bytes(good[56..64].try_into().unwrap()) as usize;
    let change = |at: usize, v: u8| {
        let mut d = good.clone();
        d[at] = v;
        wim::open(&MemDev(d, 1)).ok().and_then(|w| w.no_split())
    };
    assert!(change(13, 0x0E).is_some(), "the version of ESD");
    assert!(change(16, 0x8A).is_some(), "a part of a set");
    assert!(change(42, 2).is_some());
    assert!(change(19, 0x10).is_some(), "an unknown flag");
    assert!(change(list + 7, 0x14).is_some(), "a solid resource");
    assert!(change(list + 7, 0x20).is_some(), "an unknown flag of a resource");
    assert!(wim::open(&MemDev(good[..150].to_vec(), 1)).is_err());
}

/// Windows images of this PC. CONQUEROR_WIM: paths with ";" between them. CONQUEROR_SWM_OUT: a folder for split sets of them, so another
/// program can read the sets.
#[test]
fn real_windows_images() {
    for path in std::env::var("CONQUEROR_WIM").unwrap_or_default().split(';').filter(|p| !p.is_empty()) {
        let data = std::fs::read(path).unwrap();
        let d = MemDev(data.clone(), 1);
        let w = wim::open(&d).unwrap();
        assert_eq!(w.no_split(), None, "{path}");
        let mut n = 0;
        for e in &w.entries {
            assert!(w.check(&d, e, &mut |_| Ok(())).unwrap_or_else(|x| panic!("{path} {e:?} {x:?}")), "{path}");
            n += u32::from(e.res.flags & 4 != 0);
        }
        if let Ok(out) = std::env::var("CONQUEROR_SWM_OUT") {
            let parts = w.split(data.len() as u64, data.len() as u64 / 3).unwrap();
            let folder = format!("{out}/{}", std::path::Path::new(path).file_stem().unwrap().to_string_lossy());
            std::fs::create_dir_all(&folder).unwrap();
            for (i, p) in parts.iter().enumerate() {
                std::fs::write(format!("{folder}/install{}.swm", if i == 0 { String::new() } else { (i + 1).to_string() }), bytes(p, &data)).unwrap();
            }
        }
        println!("{path}: {} resources, {n} packed", w.entries.len());
    }
}

#[test]
fn packed_images() {
    let t = Tmp::new();
    let image = [common::content(3, 3_000_001), vec![0; 5_000_000], common::content(4, 77)].concat();
    let mut two = gz(&image[..100_000]);
    two.extend(gz(&image[100_000..]));
    let cases: Vec<(&str, Vec<u8>, bool)> = vec![
        ("a.img", image.clone(), true),
        ("a.img.gz", two, false),
        ("a.img.xz", xz(&image), true),
        ("a.img.zst", zst(&image), false),
        ("pzstd.img.zst", [&[0x50, 0x2A, 0x4D, 0x18, 4, 0, 0, 0, 1, 2, 3, 4][..], &zst(&image)].concat(), false),
        ("a.zip", zip(&[("read me.txt", b"hello", true), ("x/a.img", &image, true)]), true),
        ("b.zip", zip(&[("a.iso", &image, false)]), true),
    ];
    for (name, data, told) in cases {
        let p = t.write(name, &data);
        let mut s = Stream::open(p.as_ref()).unwrap();
        assert_eq!(s.told().is_some(), told, "{name}");
        assert_eq!(s.size(&mut |_| Ok(())).unwrap(), image.len() as u64, "{name}");
        let mut out = vec![0; image.len() + 10];
        let n = fill(&mut *s.reader().unwrap(), &mut out).unwrap();
        assert!(n == image.len() && out[..n] == image, "{name}");
        assert!(s.head(500).unwrap() == image[..500] && s.head(1 << 30).unwrap().len() == image.len(), "{name}");
        assert_eq!(s.dev().is_some(), s.pack == Pack::None);
        // a file that ends too early, and one with a wrong byte
        for bad in [data[..data.len() - 40].to_vec(), { let mut d = data.clone(); let at = d.len() / 3; d[at] ^= 0x55; d }] {
            if s.pack == Pack::None {
                continue;
            }
            drop(std::mem::replace(&mut s, Stream::open(t.write("empty", b"x").as_ref()).unwrap()));
            let p = t.write(&format!("bad-{name}"), &bad);
            let broken = Stream::open(p.as_ref()).and_then(|b| {
                let mut from = b.reader()?;
                let mut out = Vec::new();
                std::io::Read::read_to_end(&mut from, &mut out).map_err(media::stream::read_fail)
            });
            assert_eq!(broken.err().map(|e| e.code), Some("damaged"), "{name}");
            s = Stream::open(p.as_ref()).unwrap_or(s);
        }
    }
    let mut vdi = vec![0; 1024];
    vdi[64..68].copy_from_slice(&0xBEDA_107Fu32.to_le_bytes());
    for (name, data) in [("a.vdi", vdi), ("dynamic.vhd", [&b"conectix"[..], &[0; 1024]].concat()), ("a.7z", b"7z\xBC\xAF\x27\x1C----------------".to_vec()), ("two.zip", zip(&[("a.img", b"1", false), ("b.img", b"2", false)])), ("no.zip", zip(&[("a.txt", b"1", false)]))] {
        assert_eq!(Stream::open(t.write(name, &data).as_ref()).err().unwrap().code, "unsupported", "{name}");
    }
}

fn ask(op: &str, args: Value) -> Value {
    common::serve(&json!({"v": 1, "id": 1, "req": "read", "op": op, "args": args}).to_string()).pop().unwrap()
}

#[test]
fn what_a_file_is() {
    let t = Tmp::new();
    let wim = windows_wim(1);
    let mut win = iso("CCCOMA_X64", &[("sources/install.wim", &wim), ("sources/boot.wim", b"x"), ("bootmgr", b"x"), ("efi/boot/bootx64.efi", &efi(Some("Microsoft Windows Production PCA 2011")))]);
    torito(&mut win);
    let p = t.write("Win11.iso", &win);
    let r = ask("media_info", json!({"file": p}));
    let want = json!({"kind": "windows", "name": "Windows 11", "version": "10.0.26100", "arch": "x64", "label": "CCCOMA_X64", "size": win.len(), "uefi": true, "bios": false, "secure": true, "hybrid": false, "needs_split": false, "persist": null, "sum": null});
    for (k, v) in want.as_object().unwrap() {
        assert_eq!(&r[k], v, "{k} {r}");
    }

    let line = b"Ubuntu 24.04.1 LTS \"Noble Numbat\" - Release amd64 (20240827.1)";
    let ubuntu = iso("Ubuntu 24.04.1 LTS", &[(".disk/info", line), ("casper/minimal.squashfs", b"x"), ("EFI/boot/bootx64.efi", &efi(Some(MS))), ("boot/grub/grub.cfg", b"x")]);
    let p = t.write("ubuntu.iso", &ubuntu);
    t.write("SHA256SUMS", format!("{} *other.iso\n{} *ubuntu.iso\n", "1".repeat(64), "AB".repeat(32)).as_bytes());
    let r = ask("media_info", json!({"file": p}));
    for (k, v) in json!({"kind": "linux", "name": "Ubuntu 24.04.1 LTS", "version": "24.04.1", "arch": "x64", "persist": "casper", "sum": "ab".repeat(32), "sum_file": "SHA256SUMS", "uefi": true, "secure": true}).as_object().unwrap() {
        assert_eq!(&r[k], v, "{k} {r}");
    }
    let debian = iso("d-live 12", &[(".disk/info", b"Official Debian GNU/Linux Live 12.5.0 kde 2024-02-10T11:32"), ("live/filesystem.squashfs", b"x"), ("EFI/boot/bootaa64.efi", &efi(None))]);
    let p = t.write("d.iso", &debian);
    t.write("d.iso.sha256", format!("{}\n", "cd".repeat(32)).as_bytes());
    let r = ask("media_info", json!({"file": p}));
    assert!(r["persist"] == "debian" && r["arch"] == "arm64" && r["version"] == "12.5.0" && r["secure"] == false && r["sum"] == "cd".repeat(32), "{r}");

    let p = t.write("x.bin", &common::content(1, 100_000));
    assert_eq!(ask("media_info", json!({"file": p}))["kind"], "other");
    assert_eq!(ask("media_info", json!({"file": t.path("no")}))["event"], "error");
    assert_eq!(ask("media_info", json!({"file": p, "x": 1}))["code"], "protocol");
}

#[test]
fn a_blank_disk_can_t_start() {
    let r = common::TempImage::new("media-blank", &vec![0; 1 << 20]);
    let e = common::serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"media_check","disk":{},"args":{{}}}}"#, r.disk())).pop().unwrap();
    assert!(e["event"] == "done" && e["uefi"] == false && e["bios"] == false && e["secure"] == false && e["reasons"].as_array().is_some_and(|a| a.len() == 2), "{e}");
}
