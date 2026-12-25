//! Each reader against files that `qemu-img` made (tests/data/make_refs.sh): the same disk in each format.
mod image_common;

use std::io::Read;

use image_common::{ask, read_image, Tmp};
use serde_json::json;

fn unpack(t: &Tmp, name: &str, as_name: &str) -> String {
    let gz = std::fs::File::open(format!("{}/tests/data/{name}.gz", env!("CARGO_MANIFEST_DIR"))).unwrap();
    let mut data = Vec::new();
    flate2::read::GzDecoder::new(gz).read_to_end(&mut data).unwrap();
    t.write(as_name, &data)
}

#[test]
fn each_format_of_qemu_gives_the_same_disk() {
    let t = Tmp::new();
    let disk = std::fs::read(unpack(&t, "disk.img", "disk.img")).unwrap();
    assert_eq!(disk.len(), 8 << 20);
    unpack(&t, "disk.img", "flat-flat.vmdk");
    let files = [
        ("fixed.vhd", "vhd", "fixed"),
        ("dynamic.vhd", "vhd", "dynamic"),
        ("dynamic.vhdx", "vhdx", "dynamic"),
        ("fixed.vhdx", "vhdx", "fixed"),
        ("sparse.vmdk", "vmdk", "sparse"),
        ("stream.vmdk", "vmdk", "stream"),
        ("flat.vmdk", "vmdk", "flat"),
        ("v2.qcow2", "qcow2", "dynamic"),
        ("v3.qcow2", "qcow2", "dynamic"),
        ("zlib.qcow2", "qcow2", "dynamic"),
        ("zstd.qcow2", "qcow2", "dynamic"),
    ];
    for (name, format, kind) in files {
        let path = unpack(&t, name, name);
        let info = ask("image_info", json!({"image": {"path": path}}));
        assert_eq!((info.done()["format"].as_str(), info.done()["kind"].as_str()), (Some(format), Some(kind)), "{name}");
        assert_eq!(info.done()["size"], 8 << 20, "{name}");
        assert_eq!(info.rows.len(), 2, "{name}: {:?}", info.rows);
        assert!(read_image(&path, None) == disk, "{name}: the content is different");
        assert_eq!(ask("image_verify", json!({"image": {"path": path}})).done()["result"], "ok", "{name}");
    }
}

#[test]
fn the_file_systems_of_the_reference_disk() {
    let t = Tmp::new();
    let path = unpack(&t, "zstd.qcow2", "z.qcow2");
    for (part, fs, noise) in [(1, "fat12", "sub"), (2, "ext4", "sub")] {
        let list = ask("image_list", json!({"image": {"path": path}, "part": part, "folder": noise}));
        assert_eq!(list.done()["fs"], fs);
        assert_eq!(list.rows[0]["name"], "noise.bin");
        assert_eq!(list.rows[0]["size"], 40000);
        let out = t.path(fs);
        std::fs::create_dir(&out).unwrap();
        ask("image_extract", json!({"image": {"path": path}, "part": part, "items": ["/sub", "/text.txt"], "folder": out})).done();
        assert_eq!(std::fs::read(format!("{out}/sub/noise.bin")).unwrap().len(), 40000);
        assert!(std::fs::read_to_string(format!("{out}/text.txt")).unwrap().starts_with("line 0 of a text"));
    }
    let a = std::fs::read(t.path("fat12/sub/noise.bin")).unwrap();
    assert_eq!(a, std::fs::read(t.path("ext4/sub/noise.bin")).unwrap());
    // and the image of the used blocks keeps the files
    ask("image_make", json!({"source": {"path": path}, "target": {"path": t.path("u.cqimg")}})).done();
    for part in [1, 2] {
        let list = ask("image_list", json!({"image": {"path": t.path("u.cqimg")}, "part": part, "folder": "sub"}));
        assert_eq!(list.done()["total"], 1);
    }
}
