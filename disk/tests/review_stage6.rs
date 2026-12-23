//! The faults that the review of the repairs, of the removal of old backups and of the start entries found. Each test failed before its
//! correction. The tests of the start entries are in write_pc_start.rs, next to their false PC.
#![cfg(feature = "write")]
mod chain_common;
mod common;
mod copy_common;
mod image_common;
mod write_common;

use common::{exfat, fat, ntfs, parts, put};
use conqueror_disk::backup::format::{magic, open_whole, whole, Head, Keys};
use conqueror_disk::image::prune::{decide, Action, Item, Keep};
use image_common::ask;
use serde_json::{json, Value};
use std::io::Read;
use write_common::{gpt_disk, Fake, MIB};

const START: usize = MIB as usize;

/// A name for a file that is not there. The file goes away at the end.
struct Undo(String);
impl Undo {
    fn new() -> Undo {
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        Undo(std::env::temp_dir().join(format!("cq-undo6-{}-{n}.json", std::process::id())).to_str().unwrap().into())
    }
}
impl Drop for Undo {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

fn fake(data: Vec<u8>) -> Fake {
    let f = Fake::default();
    f.add("disk", data, 512);
    f
}
fn run(f: &Fake, r: &Value, undo: &Undo) -> Value {
    let mut r = r.clone();
    r["targets"] = json!([f.request_disk("disk")]);
    let file = if r["op"] == "undo" { "file" } else { "undo" };
    r[file] = json!(undo.0);
    f.apply(r)
}
fn refused(p: &Value) -> Vec<String> {
    let list = p["checks"].as_array().unwrap_or_else(|| panic!("no plan: {p}"));
    list.iter().filter(|c| c["status"] == "fail").map(|c| c["id"].as_str().unwrap().to_string()).collect()
}
/// The repair does not start, and the disk stays as it is.
fn no(what: &str, data: &[u8], r: &Value, id: &str) {
    let f = fake(data.to_vec());
    let end = run(&f, r, &Undo::new());
    assert_eq!(refused(&end), [id], "{what}: {end}");
    assert!(f.data("disk") == data, "{what}");
}
/// A GPT disk with one partition at the first MiB that is as long as its volume.
fn with(volume: &[u8]) -> Vec<u8> {
    let mib = (volume.len() as u64).div_ceil(MIB);
    let mut d = gpt_disk(mib + 3, 512, &[(1, mib, volume)]);
    let table = parts::gpt(d.len() / 512, 512, &[(MIB / 512, (MIB + volume.len() as u64) / 512 - 1, "part")]);
    d[..START].copy_from_slice(&table[..START]);
    let end = d.len() - START;
    d[end..].copy_from_slice(&table[end..]);
    d
}
fn part(op: &str, more: Value) -> Value {
    let mut v = json!({"op": op, "number": 1, "start": MIB});
    v.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
    v
}
fn unpacked(name: &str) -> Vec<u8> {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/data").join(name);
    let mut v = Vec::new();
    flate2::read::GzDecoder::new(std::fs::File::open(path).unwrap()).read_to_end(&mut v).unwrap();
    v
}

/// The first two sectors of XFS: the superblock, and the head of the first group.
fn xfs(size: usize) -> Vec<u8> {
    let mut b = vec![0u8; 1024];
    b[..4].copy_from_slice(b"XFSB");
    b[4..8].copy_from_slice(&4096u32.to_be_bytes());
    b[8..16].copy_from_slice(&(size as u64 / 4096).to_be_bytes());
    b[84..88].copy_from_slice(&(size as u32 / 4096).to_be_bytes());
    b[102..104].copy_from_slice(&512u16.to_be_bytes());
    b[512..516].copy_from_slice(b"XAGF");
    b
}
fn luks() -> Vec<u8> {
    let mut b = common::content(3, 16 << 10);
    b[..8].copy_from_slice(b"LUKS\xba\xbe\0\x02");
    b[510..512].fill(0);
    b
}

// ---- repairs

/// One sector of the MFT is bad, and the records next to it are good. They are newer than the mirror, or they are the only good ones.
#[test]
fn a_bad_sector_in_the_mft_costs_no_good_record() {
    let volume = ntfs::whole().data;
    let good = with(&volume);
    let mft = START + 4 * 4096;
    let f = fake(good.clone());
    {
        let d = f.disk("disk");
        let mut d = d.lock().unwrap();
        d.bad = vec![(mft as u64, 512)];
        d.bad_reads = d.bad.clone();
    }
    let end = run(&f, &part("mft_mirror", json!({})), &Undo::new());
    let after = f.data("disk");
    assert!(after == good, "the good records changed: {end}");
    assert!(!f.disk("disk").lock().unwrap().writes.is_empty(), "the repair writes the bad sector again: {end}");
}

/// A sector behind the last group descriptor is bad. The good descriptors know the free space, and their old copies do not.
#[test]
fn a_bad_sector_next_to_good_descriptors_replaces_none() {
    let good = with(&unpacked("ext4_metadata_csum.img.gz"));
    let f = fake(good.clone());
    {
        let d = f.disk("disk");
        let mut d = d.lock().unwrap();
        d.bad = vec![(MIB + 2048 + 512, 512)];
        d.bad_reads = d.bad.clone();
    }
    let end = run(&f, &part("ext4_super", json!({})), &Undo::new());
    assert_eq!(refused(&end), ["good"], "{end}");
    assert!(f.data("disk") == good);
}

/// NTFS leaves its MFT and the copy of its boot sector when another file system comes to the partition.
#[test]
fn an_old_file_system_never_wins_over_a_new_one() {
    let mut volume = ntfs::whole().data;
    let new = xfs(volume.len());
    put(&mut volume, 0, &new);
    let boot = |from: &str| part("boot_repair", json!({"from": from}));
    no("xfs over ntfs, from the copy", &with(&volume), &boot("backup"), "other_fs");
    let end = volume.len() - 512;
    volume[end..].fill(0);
    no("xfs over ntfs, from the values", &with(&volume), &boot("values"), "other_fs");
    volume[..512].fill(0);
    volume[3..11].copy_from_slice(b"-FVE-FS-");
    no("BitLocker over ntfs", &with(&volume), &boot("values"), "other_fs");
    // a good exFAT volume needs no boot sector
    no("exfat", &with(&exfat::build().data), &boot("values"), "good");
    // the superblock of ext is gone, because XFS is there now
    let mut volume = unpacked("ext4_metadata_csum.img.gz");
    volume[1024..2048].fill(0);
    let new = xfs(volume.len());
    put(&mut volume, 0, &new);
    no("xfs over ext", &with(&volume), &part("ext4_super", json!({})), "other_fs");
}

/// The disk is one encrypted volume (or one file system) without a table. A new table or an old GPT at the end would go over its keys.
#[test]
fn no_table_goes_over_a_disk_without_partitions() {
    let fat = fat::build(32).data;
    let n = (fat.len() as u64).next_multiple_of(512);
    let old = gpt_disk(16, 512, &[(1, 2, b"one"), (8, 7, &fat)]);
    for (what, head) in [("luks", luks()), ("xfs", xfs(old.len())), ("lvm", { let mut b = vec![0; 1024]; b[512..520].copy_from_slice(b"LABELONE"); b })] {
        let mut d = old.clone();
        d[..START].fill(0);
        put(&mut d, 0, &head);
        no(what, &d, &json!({"op": "gpt_repair", "keep": null}), "style");
        let end = d.len() - START;
        d[end..].fill(0);
        no(what, &d, &json!({"op": "table_add", "start": 8 * MIB, "length": n}), "table");
    }
}

/// A new GPT takes the last sectors of the disk too. They can be the end of another partition that is lost.
#[test]
fn a_new_table_leaves_the_end_of_the_disk() {
    let fat = fat::build(32).data;
    let n = (fat.len() as u64).next_multiple_of(512);
    let mut d = vec![0u8; 16 * START];
    put(&mut d, 4 * START, &fat);
    let end = d.len() - 9000;
    put(&mut d, end, &common::content(8, 9000));
    let f = fake(d.clone());
    let done = run(&f, &json!({"op": "table_add", "start": 4 * MIB, "length": n}), &Undo::new());
    assert_eq!(done["event"], "done", "{done}");
    let after = f.data("disk");
    assert!(after[512..] == d[512..] && after[446 + 4] == 0x0C, "an MBR takes only the first sector");
}

/// Two cards of one kind have the same size and the same partitions. The old bytes of one card must not go to the other one.
#[test]
fn an_undo_goes_only_to_its_own_disk() {
    let volume = fat::build(32).data;
    let first = START + usize::from(u16::from_le_bytes([volume[14], volume[15]])) * 512;
    let one = with(&volume);
    let mut two = volume.clone();
    put(&mut two, 67, &[9, 9, 9, 9]);
    put(&mut two, 6 * 512 + 67, &[9, 9, 9, 9]);
    let mut two = with(&two);
    // the disk IDs of the two tables are the same, as after a copy of a card
    let undo = Undo::new();
    let mut damaged = one.clone();
    damaged[first..first + 512].fill(0);
    let f = fake(damaged.clone());
    assert_eq!(run(&f, &part("fat_repair", json!({})), &undo)["event"], "done");
    no_undo(&two, &undo);
    // another table and the same volume
    two = one.clone();
    put(&mut two, 440, &[1, 2, 3, 4]);
    no_undo(&two, &undo);
    // its own disk takes the bytes back, also after a change that is not a part of its identity
    f.disk("disk").lock().unwrap().data[START + 65] ^= 1;
    damaged[START + 65] ^= 1;
    assert_eq!(run(&f, &json!({"op": "undo"}), &undo)["event"], "done");
    assert!(f.data("disk") == damaged);
}
fn no_undo(data: &[u8], undo: &Undo) {
    let f = fake(data.to_vec());
    let end = run(&f, &json!({"op": "undo"}), undo);
    assert_eq!(refused(&end), ["other_disk"], "{end}");
    assert!(f.data("disk") == data);
}

// ---- old images

const DAY: i64 = 86_400_000;
fn item(n: u8, parent: Option<u8>, time: i64) -> Item {
    let id = |n: u8| ([n; 16], [n; 32]);
    Item { id: id(n), parent: parent.map(id), stands: Vec::new(), group: [0; 16], time, size: 100, verified: false, pinned: false, latest: false, protected: false }
}
fn words(items: &[Item], k: &Keep) -> Vec<&'static str> {
    let word = |a: &Action| match a {
        Action::Keep(w) => w,
        Action::Join => "JOIN",
        Action::Remove => "-",
        Action::Broken => "broken",
    };
    decide(items, k).actions.iter().map(word).collect()
}
fn rule(last: u64, now: i64) -> Keep {
    Keep { last, joins: true, now, ..Default::default() }
}

/// The clock of the PC was wrong for one backup.
#[test]
fn a_wrong_clock_removes_no_new_image() {
    // the image from the future is not the newest one, and it does not go
    let l = [item(1, None, DAY), item(2, None, 2 * DAY), item(3, None, 900 * DAY), item(4, None, 3 * DAY)];
    assert_eq!(words(&l, &rule(1, 3 * DAY)), ["-", "-", "future", "newest"]);
    // the clock went back: the image that this run made has the oldest time
    let mut l = [item(1, None, 5 * DAY), item(2, None, 6 * DAY), item(3, None, 0)];
    (l[0].verified, l[1].verified, l[2].verified, l[2].latest) = (true, true, true, true);
    assert_eq!(words(&l, &rule(1, DAY / 2 + 6 * DAY)), ["-", "newest", "good"]);
    // an image is never older than the one before it
    let l = [item(1, None, 5 * DAY), item(2, Some(1), DAY), item(3, Some(2), 2 * DAY)];
    assert_eq!(words(&l, &rule(1, 6 * DAY)), ["-", "-", "JOIN"]);
}

/// A joined image that does not open is no reason to remove the image that it stands for.
#[test]
fn a_broken_joined_image_replaces_nothing() {
    let mut joined = item(7, Some(200), 2);
    joined.stands = vec![item(2, None, 0).id];
    assert_eq!(words(&[item(1, None, 1), item(2, Some(1), 2), joined], &rule(1, DAY)), ["-", "JOIN", "broken"]);
    // two images that stand for each other
    let (mut a, mut b) = (item(1, None, 1), item(2, None, 2));
    (a.stands, b.stands) = (vec![b.id], vec![a.id]);
    assert_ne!(words(&[a, b], &rule(1, DAY)), ["-", "-"]);
}

fn args(c: &chain_common::Chain, more: Value) -> Value {
    let mut a = json!({"folder": c.t.0.to_string_lossy(), "keep": {"last": 1}, "one_source": true});
    for (k, v) in more.as_object().unwrap() {
        a[k] = v.clone();
    }
    a
}
fn prune(c: &chain_common::Chain, more: Value) -> image_common::Answer {
    let mut a = args(c, more);
    a["plan"] = ask("image_prune_plan", a.clone()).done()["plan"].clone();
    let p = ask("image_prune", a);
    p.done();
    p
}
fn images(c: &chain_common::Chain) -> Vec<String> {
    c.t.names().into_iter().filter(|n| n.contains(".cqimg")).collect()
}

/// The words in the app: "Keep this image, also when a rule removes old backups".
#[test]
fn a_protected_image_stays() {
    let mut c = chain_common::Chain::new(70, 3, None);
    for n in ["a.cqimg", "b.cqimg", "c.cqimg"] {
        c.make(n, None, 0);
    }
    ask("image_protect", json!({"path": c.t.path("a.cqimg"), "on": true})).done();
    prune(&c, json!({}));
    assert_eq!(images(&c), ["a.cqimg", "c.cqimg"]);
    assert_eq!(ask("image_protect", json!({"path": c.t.path("a.cqimg")})).done()["protected"], true);
    // a protection that comes after the plan counts too
    c.make("d.cqimg", None, 0);
    let mut a = args(&c, json!({}));
    a["plan"] = ask("image_prune_plan", a.clone()).done()["plan"].clone();
    ask("image_protect", json!({"path": c.t.path("c.cqimg"), "on": true})).done();
    assert_eq!(ask("image_prune", a).code(), "changed");
    assert_eq!(images(&c), ["a.cqimg", "c.cqimg", "d.cqimg"]);
    for n in ["a.cqimg", "c.cqimg"] {
        ask("image_protect", json!({"path": c.t.path(n), "on": false})).done();
    }
}

/// Two PCs save their disks with jobs of the same name to one network folder.
#[test]
fn the_rule_of_one_pc_leaves_the_images_of_another() {
    let mut c = chain_common::Chain::new(71, 3, None);
    let mut ids = Vec::new();
    for (n, source) in [("a1.cqimg", 1u8), ("b1.cqimg", 2), ("a2.cqimg", 1), ("b2.cqimg", 2)] {
        let done = c.make(n, None, 0);
        ids.push(done["uuid"].as_str().unwrap().to_string());
        // the source comes after the header fields and 2 + n * 48 bytes: `forge` finds it by its length from the end
        chain_common::forge(&c.t.path(n), |h| h[SOURCE..SOURCE + 16].fill(source));
        let info = ask("image_info", json!({"image": {"path": c.t.path(n)}}));
        assert_eq!(info.done()["source"], format!("{source:02x}").repeat(16), "the place of the source in the header");
    }
    // the first PC knows only its own images
    prune(&c, json!({"one_source": true, "verified": [ids[2], ids[0]]}));
    assert_eq!(images(&c), ["a2.cqimg", "b1.cqimg", "b2.cqimg"]);
}
const SOURCE: usize = conqueror_disk::image::cqimg::AT_SOURCE;

/// A job writes an image now, and its file names the image before it.
#[test]
fn an_image_that_a_job_makes_keeps_its_parent() {
    let mut c = chain_common::chain(72, 1, 4, None);
    c.make("new.cqimg", Some("g1.cqimg"), 0);
    std::fs::rename(c.t.path("new.cqimg"), c.t.path("new.cqimg.part")).unwrap();
    let mut other = chain_common::start_disk(5, 4);
    std::mem::swap(&mut c.disk, &mut other);
    c.make("z.cqimg", None, 0);
    prune(&c, json!({"one_source": true}));
    assert_eq!(images(&c), ["g0.cqimg", "g1.cqimg", "new.cqimg.part", "z.cqimg"]);
}

// ---- old versions of files

/// Changes the name of the PC in the record of a version, as if another PC made it.
fn other_pc(store: &std::path::Path, id: &str) {
    let read = |p: std::path::PathBuf| std::fs::read(p).unwrap();
    let own = Head::read(&read(store.join("conqueror-backup.cqs")), magic::STORE).unwrap();
    let keys = Keys::new(&own, None, false).unwrap();
    let path = store.join("versions").join(format!("{id}.cqv"));
    let (_, body) = open_whole(&read(path.clone()), magic::VERSION, &own, &keys).unwrap();
    let mut v: Value = serde_json::from_slice(&body).unwrap();
    v["machine"] = json!("OTHER-PC");
    let head = own.other(magic::VERSION, 0).unwrap();
    let mut p = std::fs::metadata(&path).unwrap().permissions();
    #[allow(clippy::permissions_set_readonly_false)]
    p.set_readonly(false);
    std::fs::set_permissions(&path, p).unwrap();
    std::fs::write(&path, whole(&head, &keys, v.to_string().as_bytes()).unwrap()).unwrap();
}

/// Two PCs save files to one store with jobs of the same name.
#[test]
fn the_rule_of_one_pc_leaves_the_versions_of_another() {
    let e = copy_common::Env::with("two-pcs", Default::default());
    let mut ids = Vec::new();
    for i in 0..4 {
        e.write("s/a.txt", format!("text {i}").as_bytes());
        let a = e.call("backup_run", json!({"store": e.text("store"), "sources": [e.text("s")], "name": "Documents"}));
        assert!(a.error.is_none(), "{:?}", a.error);
        ids.push(a.done["version"].as_str().unwrap().to_string());
    }
    other_pc(&e.path("store"), &ids[0]);
    other_pc(&e.path("store"), &ids[1]);
    let a = e.call("backup_prune", json!({"store": e.text("store"), "keep": {"last": 1}, "name": "Documents"}));
    assert!(a.error.is_none(), "{:?}", a.error);
    let list = e.call("backup_list", json!({"store": e.text("store")}));
    let mut left: Vec<String> = list.rows().iter().map(|r| r["version"].as_str().unwrap().to_string()).collect();
    left.sort();
    assert_eq!(left, [&ids[0][..], &ids[1], &ids[3]]);
}

/// The files of the versions are gone, but their blocks are there. "All files of all 0 backups are right" would be wrong.
#[test]
fn a_check_tells_about_lost_versions() {
    let e = copy_common::Env::with("lost-versions", Default::default());
    let store = json!({"store": e.text("store")});
    let run = |text: &str| {
        e.write("s/a.txt", text.as_bytes());
        let a = e.call("backup_run", json!({"store": e.text("store"), "sources": [e.text("s")]}));
        assert!(a.error.is_none(), "{:?}", a.error);
        a.done["version"].as_str().unwrap().to_string()
    };
    let ids = [run("one"), run("two")];
    assert_eq!(e.call("backup_check", store.clone()).done["result"], "ok");
    let gone = |id: &str| {
        let p = e.path(&format!("store/versions/{id}.cqv"));
        let mut m = std::fs::metadata(&p).unwrap().permissions();
        #[allow(clippy::permissions_set_readonly_false)]
        m.set_readonly(false);
        std::fs::set_permissions(&p, m).unwrap();
        std::fs::remove_file(&p).unwrap();
    };
    gone(&ids[1]);
    assert_eq!(e.call("backup_check", store.clone()).done["result"], "repair");
    gone(&ids[0]);
    let a = e.call("backup_check", store.clone());
    assert_eq!(a.done["result"], "repair", "{:?}", a.rows());
    assert_eq!(e.call("backup_repair", store.clone()).done["versions_restored"], 2);
    assert_eq!(e.call("backup_check", store).done["result"], "ok");
}
