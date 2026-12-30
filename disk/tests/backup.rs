//! Backups with versions, against a model of the files. All stores and sources are temporary folders.
mod copy_common;
use copy_common::*;
use conqueror_disk::copy::Hooks;
use serde_json::{json, Value};
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, SystemTime};

/// Small packs, so little data makes many of them.
fn small() -> Hooks {
    Hooks { pack: Some(64 << 10), lock_wait: Some(Duration::from_millis(300)), ..Default::default() }
}

/// Numbers that look random and are the same in each run of a test.
struct Dice(u64);
impl Dice {
    fn next(&mut self, n: u64) -> u64 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (self.0 >> 33) % n.max(1)
    }
}

/// What a tree has: the path, and the kind, the time and the bytes.
type Tree = BTreeMap<String, (char, Option<SystemTime>, Vec<u8>)>;

fn scan(root: &Path) -> Tree {
    fn go(p: &Path, rel: &str, out: &mut Tree) {
        for e in fs::read_dir(p).unwrap() {
            let e = e.unwrap();
            let name = format!("{rel}/{}", e.file_name().to_string_lossy());
            let m = fs::symlink_metadata(e.path()).unwrap();
            if m.is_symlink() {
                out.insert(name, ('l', None, fs::read_link(e.path()).unwrap().to_string_lossy().into_owned().into_bytes()));
            } else if m.is_dir() {
                out.insert(name.clone(), ('d', m.modified().ok(), Vec::new()));
                go(&e.path(), &name, out);
            } else {
                out.insert(name, ('f', m.modified().ok(), fs::read(e.path()).unwrap()));
            }
        }
    }
    let mut out = Tree::new();
    go(root, "", &mut out);
    out
}

/// Gives a file an old time, so the next run can trust it.
fn age(p: &Path, secs: u64) {
    let t = SystemTime::UNIX_EPOCH + Duration::from_secs(1_600_000_000 + secs);
    fs::File::options().write(true).open(p).unwrap().set_modified(t).unwrap();
}

struct Backup {
    env: Env,
    password: Option<&'static str>,
}
impl Backup {
    fn new(name: &str, hooks: Hooks) -> Backup {
        Backup { env: Env::with(name, hooks), password: None }
    }
    fn args(&self, more: Value) -> Value {
        let mut a = json!({"store": self.env.text("store")});
        if let Some(p) = self.password {
            a["password"] = json!(p);
        }
        for (k, v) in more.as_object().unwrap() {
            a[k] = v.clone();
        }
        a
    }
    fn call(&self, op: &str, more: Value) -> Answer {
        let a = self.env.call(op, self.args(more));
        for e in &a.events {
            assert!(e.to_string().len() < 60_000);
        }
        a
    }
    fn good(&self, op: &str, more: Value) -> Answer {
        let a = self.call(op, more);
        assert!(a.error.is_none(), "{op}: {:?} {:?}", a.error, a.events.iter().rev().take(5).collect::<Vec<_>>());
        a
    }
    /// A run of the folder `s`. The version.
    fn run(&self) -> String {
        let a = self.good("backup_run", json!({"sources": [self.env.text("s")]}));
        assert_eq!(a.done["complete"], true, "{:?}", a.rows());
        a.done["version"].as_str().unwrap().into()
    }
    fn restored(&self, version: &str, to: &str) -> Tree {
        let a = self.good("backup_restore", json!({"version": version, "to": self.env.text(to)}));
        assert_eq!(a.done["failed"], 0, "{:?}", a.rows());
        assert_eq!(a.done["checked"], true);
        scan(&self.env.path(&format!("{to}/s")))
    }
    fn check(&self, read: Value) -> Answer {
        self.good("backup_check", json!({"read": read}))
    }
    /// The store has nothing for a repair.
    fn sound(&self) {
        let a = self.check(json!("all"));
        assert_eq!(a.done["result"], "ok", "{:?} {}", a.rows(), a.done);
    }
    fn files(&self, folder: &str) -> Vec<PathBuf> {
        let mut out = Vec::new();
        let mut stack = vec![self.env.path(&format!("store/{folder}"))];
        while let Some(d) = stack.pop() {
            for e in fs::read_dir(d).unwrap().flatten() {
                if e.path().is_dir() { stack.push(e.path()) } else { out.push(e.path()) }
            }
        }
        out.sort();
        out
    }
}

#[allow(clippy::permissions_set_readonly_false)]
fn change(p: &Path, f: impl FnOnce(&mut Vec<u8>)) {
    let mut b = fs::read(p).unwrap();
    f(&mut b);
    let mut m = fs::metadata(p).unwrap().permissions();
    m.set_readonly(false);
    fs::set_permissions(p, m).unwrap();
    fs::write(p, b).unwrap();
}
fn delete(p: &Path) {
    change(p, |_| {});
    fs::remove_file(p).unwrap();
}

/// Some changes in the tree: new, longer, shorter, other and removed files, and new names for files and folders.
fn shake(root: &Path, dice: &mut Dice, round: u64) {
    fs::create_dir_all(root).unwrap();
    for k in 0..12 {
        let mut all: Vec<(String, char)> = scan(root).into_iter().map(|(p, x)| (p, x.0)).collect();
        all.push((String::new(), 'd'));
        let (at, what) = all[dice.next(all.len() as u64) as usize].clone();
        let p = root.join(at.trim_start_matches('/'));
        let n = dice.next(1 << 30);
        let name = ["a", "B", "Datei \u{e4}\u{20ac}", "x.txt", "dot.", "long name with spaces"][n as usize % 6];
        match (what, dice.next(10)) {
            ('d', 0..=2) => {
                let _ = fs::create_dir(p.join(format!("{name}{round}-{k}d")));
            }
            ('d', 3) if !at.is_empty() => fs::remove_dir_all(&p).unwrap(),
            ('d', 4) if !at.is_empty() => {
                let _ = fs::rename(&p, p.with_file_name(format!("moved {round} {k}")));
            }
            ('d', _) => {
                let size = [0, 1, 50, 5000, 90_000, 1_300_000][dice.next(6) as usize];
                fs::write(p.join(format!("{name}{round}-{k}")), data(n, size)).unwrap();
            }
            (_, 0..=2) => fs::remove_file(&p).unwrap(),
            (_, 3) => fs::rename(&p, p.with_file_name(p.file_name().unwrap().to_str().unwrap().to_uppercase())).unwrap(),
            (_, 4) => age(&p, n % 1000),
            _ => {
                let mut b = fs::read(&p).unwrap();
                let i = dice.next(b.len() as u64 + 1) as usize;
                // the same size now and then: only the time tells
                if !b.is_empty() && n % 2 == 0 { let n = b.len().min(9999); b[i % n] ^= 1 } else { b.splice(i..i, *b"more"); }
                fs::write(&p, b).unwrap();
            }
        }
    }
}

fn model(name: &str, password: Option<&'static str>, versions: u64) {
    let mut b = Backup::new(name, small());
    b.password = password;
    let mut dice = Dice(password.map_or(7, |p| p.len() as u64));
    let mut all: Vec<(String, Tree)> = Vec::new();
    for round in 0..versions {
        shake(&b.env.path("s"), &mut dice, round);
        let tree = scan(&b.env.path("s"));
        all.push((b.run(), tree));
        // a new process now and then
        if round % 7 == 3 {
            b.env.again(small());
        }
    }
    let ids: Vec<&String> = all.iter().map(|a| &a.0).collect();
    assert!(ids.is_sorted());
    for (i, (id, tree)) in all.iter().enumerate() {
        assert_eq!(&b.restored(id, &format!("out{i}")), tree, "version {i}");
    }
    let c = b.check(json!("all"));
    assert_eq!((&c.done["result"], &c.done["versions_good"]), (&json!("ok"), &json!(versions)), "{:?}", c.rows());

    // half of the versions go, and the others are still the same
    let gone: Vec<&String> = ids.iter().step_by(2).copied().collect();
    let p = b.good("backup_prune", json!({"versions": gone}));
    assert_eq!(p.done["kept"].as_u64().unwrap(), versions - gone.len() as u64);
    assert!(p.done["freed"].as_u64().unwrap() > 0);
    b.env.again(small());
    assert_eq!(b.check(json!("all")).done["result"], "ok");
    for (i, (id, tree)) in all.iter().enumerate().filter(|(_, a)| !gone.contains(&&a.0)) {
        assert_eq!(&b.restored(id, &format!("again{i}")), tree, "version {i} after the prune");
    }
    for id in gone {
        assert_eq!(b.call("backup_restore", json!({"version": id, "to": b.env.text("no")})).error.unwrap(), "gone");
    }
}

#[test]
fn twenty_versions_and_a_model() {
    model("model", None, 20);
}
#[test]
fn versions_with_a_password() {
    model("model-secret", Some("correct horse"), 6);
}

#[test]
fn unchanged_files_are_not_read() {
    let reads = Arc::new(Mutex::new(Vec::<String>::new()));
    let seen = reads.clone();
    let hooks = Hooks {
        read: Some(Arc::new(move |p, _, _| {
            seen.lock().unwrap().push(p.file_name().unwrap().to_string_lossy().into_owned());
            None
        })),
        ..small()
    };
    let b = Backup::new("unchanged", hooks);
    for i in 0..20 {
        let p = b.env.write(&format!("s/d{}/f{i}", i % 3), &data(i, 4000));
        age(&p, i);
    }
    let first = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
    assert_eq!((&first["read_files"], &first["files"], &first["same"], &first["checked"]), (&json!(20), &json!(20), &json!(0), &json!(true)));
    reads.lock().unwrap().clear();
    let second = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
    assert_eq!((&second["read_files"], &second["same"], &second["bytes"]), (&json!(0), &json!(20), &json!(80_000)));
    assert!(reads.lock().unwrap().is_empty());
    // the same size, another time
    let p = b.env.write("s/d0/f0", &data(99, 4000));
    age(&p, 500);
    // the same size and time, another file
    fs::remove_file(b.env.path("s/d1/f1")).unwrap();
    fs::write(b.env.path("s/d1/f1x"), data(98, 4000)).unwrap();
    fs::rename(b.env.path("s/d1/f1x"), b.env.path("s/d1/f1")).unwrap();
    age(&b.env.path("s/d1/f1"), 1);
    // new names for a folder: a read, but no new bytes of files
    fs::rename(b.env.path("s/d2"), b.env.path("s/D2 new")).unwrap();
    let third = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
    let read = reads.lock().unwrap().clone();
    assert!(read.contains(&"f0".into()) && read.contains(&"f1".into()) && !read.contains(&"f3".into()));
    let new = third["new_bytes"].as_u64().unwrap();
    assert!((8000..12_000).contains(&new), "{new}");
    let full = b.good("backup_run", json!({"sources": [b.env.text("s")], "full_read": true})).done;
    assert_eq!(full["read_files"], 20);
    assert!(full["new_bytes"].as_u64().unwrap() < 1500, "{full}");
    let tree = scan(&b.env.path("s"));
    assert_eq!(b.restored(full["version"].as_str().unwrap(), "o"), tree);
}

/// A file that changes again in the moment of the backup, with the same size and time, is read again.
#[test]
fn a_change_with_the_same_time() {
    let b = Backup::new("fresh", small());
    let p = b.env.write("s/a", b"one");
    let t = SystemTime::now();
    fs::File::options().write(true).open(&p).unwrap().set_modified(t).unwrap();
    b.run();
    fs::write(&p, b"two").unwrap();
    fs::File::options().write(true).open(&p).unwrap().set_modified(t).unwrap();
    let v = b.run();
    assert_eq!(b.restored(&v, "o")["/a"].2, b"two");
}

#[test]
fn a_change_in_a_large_file_costs_little() {
    let b = Backup::new("large", Hooks { pack: Some(4 << 20), ..small() });
    let mut big = data(5, 40 << 20);
    b.env.write("s/big", &big);
    let one = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
    assert!(one["new_bytes"].as_u64().unwrap() >= 40 << 20);
    big.splice(1_000_000..1_000_000, *b"inserted near the start");
    b.env.write("s/big", &big);
    let two = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
    assert!(two["new_bytes"].as_u64().unwrap() < 9 << 20, "{two}");
    assert_eq!(b.restored(two["version"].as_str().unwrap(), "o")["/big"].2, big);
}

#[test]
fn failures_do_not_stop_a_run() {
    #[cfg(windows)]
    let (busy, bad) = (32, 23);
    #[cfg(unix)]
    let (busy, bad) = (16, 5);
    let on = Arc::new(AtomicBool::new(true));
    let now = on.clone();
    let hooks = Hooks {
        read: Some(Arc::new(move |p, at, _| {
            let e = |n| Some(std::io::Error::from_raw_os_error(n));
            if !now.load(Ordering::Relaxed) { None } else if p.ends_with("open") { e(busy) } else if p.ends_with("weak") && at > 0 { e(bad) } else { None }
        })),
        ..small()
    };
    let b = Backup::new("failures", hooks);
    for n in ["open", "weak", "good", "z/last"] {
        b.env.write(&format!("s/{n}"), &data(n.len() as u64, 1_500_000));
    }
    let gone = b.env.text("not here");
    let a = b.good("backup_run", json!({"sources": [b.env.text("s"), gone]}));
    assert_eq!((&a.done["complete"], &a.done["failed"], &a.done["in_use"], &a.done["files"]), (&json!(false), &json!(3), &json!(1), &json!(2)));
    let mut codes = a.codes();
    codes.sort();
    assert_eq!(codes, ["damaged", "gone", "in_use"]);
    let v = a.done["version"].as_str().unwrap();
    let p = b.good("backup_problems", json!({"version": v}));
    assert_eq!((p.rows().len(), &p.done["total"]), (3, &json!(3)));
    assert!(p.rows().iter().any(|r| r["path"] == json!(gone)));
    assert_eq!(b.good("backup_problems", json!({"version": v, "from": 2, "count": 1})).rows().len(), 1);
    let list = b.good("backup_list", json!({}));
    assert_eq!((&list.rows()[0]["complete"], &list.rows()[0]["failed"]), (&json!(false), &json!(3)));
    let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
    assert_eq!((&r.done["files"], &r.done["complete"]), (&json!(2), &json!(false)));
    // no source at all: no version
    assert_eq!(b.call("backup_run", json!({"sources": [gone]})).error.unwrap(), "gone");
    on.store(false, Ordering::Relaxed);
    b.run();
}

/// Each damaged byte is found, no file gets wrong bytes, and the next run brings the lost blocks back.
#[test]
fn flipped_bits() {
    for password in [None, Some("p")] {
        let mut b = Backup::new("bits", small());
        b.password = password;
        let mut dice = Dice(3);
        for i in 0..40 {
            let p = b.env.write(&format!("s/d{}/f{i}", i % 4), &data(i, 1 + dice.next(60_000) as usize));
            age(&p, i);
        }
        let v = b.run();
        let tree = scan(&b.env.path("s"));
        for round in 0..20 {
            let packs: Vec<PathBuf> = b.files("packs").into_iter().filter(|p| p.extension().is_some_and(|e| e == "pack")).collect();
            let p = &packs[dice.next(packs.len() as u64) as usize];
            // the first 256 bytes are the head: a repair makes it again
            let at = 256 + dice.next(fs::metadata(p).unwrap().len() - 256) as usize;
            change(p, |x| x[at] ^= 1 << dice.next(8));
            b.env.again(small());
            let c = b.check(json!("all"));
            assert_ne!(c.done["result"], "ok", "round {round} {at} {p:?}");
            assert_eq!(c.done["marked"], true);
            // a file is complete or it is not there
            let r = b.call("backup_restore", json!({"version": v, "to": b.env.text(&format!("o{round}"))}));
            // without the list of the sources there is nothing to start with
            assert!(r.error.is_none() || r.error.as_deref() == Some("damaged"));
            let out = b.env.path(&format!("o{round}/s"));
            let got = if out.exists() { scan(&out) } else { Tree::new() };
            for (path, x) in got.iter().filter(|x| x.1.0 == 'f') {
                assert_eq!(x, &tree[path], "{path}");
            }
            let lost = tree.values().filter(|x| x.0 == 'f').count() - got.values().filter(|x| x.0 == 'f').count();
            assert!(lost == 0 || r.error.is_some() || r.done["failed"].as_u64().unwrap() > 0);
            // the store heals itself: the block comes back with the next run, and a repair puts the lists in order
            b.run();
            b.good("backup_repair", json!({}));
            let c = b.check(json!("all"));
            assert_eq!(c.done["result"], "ok", "round {round}: {} {:?}", c.done, c.rows());
            assert_eq!(b.restored(&v, &format!("p{round}")), tree);
        }
    }
}

/// The packs alone are enough.
#[test]
fn only_the_packs_are_left() {
    let mut b = Backup::new("packs", small());
    b.password = Some("x");
    let mut dice = Dice(11);
    let mut all = Vec::new();
    for round in 0..5 {
        shake(&b.env.path("s"), &mut dice, round);
        all.push((b.run(), scan(&b.env.path("s"))));
    }
    for f in b.files("index").iter().chain(&b.files("versions")) {
        delete(f);
    }
    delete(&b.env.path("store/conqueror-backup.cqs"));
    b.env.again(small());
    assert_eq!(b.good("backup_list", json!({})).rows().len(), 0);
    let r = b.good("backup_repair", json!({}));
    assert_eq!(r.done["versions_restored"], 5);
    assert_eq!(b.good("backup_list", json!({})).rows().len(), 5);
    for (i, (id, tree)) in all.iter().enumerate() {
        assert_eq!(&b.restored(id, &format!("o{i}")), tree);
    }
    assert_eq!(b.check(json!("all")).done["result"], "ok");
    // each file of the store with wrong bytes
    for f in b.files("versions").iter().chain(&b.files("index")).chain(&[b.env.path("store/conqueror-backup.cqs")]) {
        change(f, |x| x[200] ^= 1);
    }
    b.env.again(small());
    assert!(b.good("backup_list", json!({})).rows().iter().all(|r| r["damaged"] == true));
    assert_eq!(b.check(json!("index")).done["result"], "damaged");
    // nobody knows what the damaged versions need
    let p = b.call("backup_prune", json!({"keep": {"last": 1}}));
    assert_eq!(p.error.unwrap(), "damaged");
    assert_eq!(b.good("backup_repair", json!({})).done["versions_restored"], 5);
    assert_eq!(b.restored(&all[2].0, "again"), all[2].1);
    // the start of each pack
    for f in b.files("packs") {
        change(&f, |x| x[..256].fill(0));
    }
    // without one good start the values for the key are gone, but the first file of the store has them too
    b.env.again(small());
    assert_eq!(b.good("backup_repair", json!({})).done["packs_damaged"], 0);
    assert_eq!(b.check(json!("all")).done["result"], "ok");
    assert_eq!(b.restored(&all[4].0, "last"), all[4].1);
}

#[test]
fn a_full_drive() {
    let left = Arc::new(AtomicU64::new(u64::MAX));
    let room = left.clone();
    #[cfg(windows)]
    let full = 112;
    #[cfg(unix)]
    let full = 28;
    let hooks = Hooks {
        write: Some(Arc::new(move |p, _| {
            let store = p.to_string_lossy().contains("store");
            let r = room.load(Ordering::Relaxed);
            if store && r != u64::MAX {
                if r == 0 {
                    return Some(std::io::Error::from_raw_os_error(full));
                }
                room.store(r - 1, Ordering::Relaxed);
            }
            None
        })),
        ..small()
    };
    let b = Backup::new("full", hooks);
    for i in 0..30 {
        b.env.write(&format!("s/{i}"), &data(i, 30_000));
    }
    let first = b.run();
    let tree = scan(&b.env.path("s"));
    for i in 30..60 {
        b.env.write(&format!("s/{i}"), &data(i, 30_000));
    }
    // the drive is full after some writes, at each place of the run
    let mut last = u64::MAX;
    for n in 0..100 {
        left.store(n, Ordering::Relaxed);
        let a = b.call("backup_run", json!({"sources": [b.env.text("s")]}));
        left.store(u64::MAX, Ordering::Relaxed);
        if a.error.is_none() {
            // the blocks of the runs before were there
            last = a.done["new_bytes"].as_u64().unwrap();
            break;
        }
        assert_eq!(a.error.as_deref(), Some("full"), "{n}");
        assert_eq!(b.good("backup_list", json!({})).rows().len(), 1);
        assert_eq!(b.restored(&first, &format!("o{n}")), tree);
        assert!(!b.files("").iter().any(|f| f.to_string_lossy().ends_with(".part")));
    }
    assert!(last < 200_000, "{last}");
    assert_eq!(b.check(json!("all")).done["result"], "ok");
    // a target that is full: no half file, and the old file stays
    b.env.write("t/s/1", b"mine");
    let hook: conqueror_disk::copy::WriteFault = Arc::new(move |p, _| p.to_string_lossy().ends_with(".part").then(|| std::io::Error::from_raw_os_error(full)));
    let mut b = b;
    b.env.again(Hooks { write: Some(hook), ..small() });
    let r = b.good("backup_restore", json!({"version": first, "to": b.env.text("t"), "conflict": "replace"}));
    assert_eq!((&r.done["failed"], &r.done["files"]), (&json!(30), &json!(0)));
    assert_eq!(fs::read_dir(b.env.path("t/s")).unwrap().count(), 1);
    assert_eq!(b.env.read("t/s/1"), b"mine");
}

/// The drive gives back other bytes than it got.
#[test]
fn a_drive_that_lies() {
    for times in [1, 100] {
        let n = Arc::new(AtomicU64::new(times));
        let hooks = Hooks {
            written: Some(Arc::new(move |p| {
                if p.to_string_lossy().contains("packs") && n.try_update(Ordering::Relaxed, Ordering::Relaxed, |x| x.checked_sub(1)).is_ok() {
                    change(p, |b| b[300] ^= 1);
                }
            })),
            ..small()
        };
        let b = Backup::new("lies", hooks);
        b.env.write("s/a", &data(1, 100_000));
        let a = b.call("backup_run", json!({"sources": [b.env.text("s")]}));
        if times == 1 {
            assert_eq!(a.done["complete"], true);
            assert_eq!(b.check(json!("all")).done["result"], "ok");
        } else {
            assert_eq!(a.error.unwrap(), "different");
            assert!(b.good("backup_list", json!({})).rows().is_empty());
        }
    }
}

#[test]
fn one_change_at_a_time() {
    let b = Backup::new("lock", small());
    b.env.write("s/a", b"x");
    b.run();
    // another PC that crashed: its sign of life stands still
    let lock = b.env.path("store/lock");
    fs::write(&lock, json!({"machine": "OTHER-PC", "beat": 5}).to_string()).unwrap();
    b.run();
    assert!(fs::read(&lock).unwrap().is_empty());
    // another PC that is alive
    fs::write(&lock, json!({"machine": "OTHER-PC", "beat": 5}).to_string()).unwrap();
    #[cfg(unix)]
    {
        let (stop, at) = (Arc::new(AtomicBool::new(false)), lock.clone());
        let end = stop.clone();
        let t = std::thread::spawn(move || {
            for i in 6.. {
                if end.load(Ordering::Relaxed) { return }
                fs::write(&at, json!({"machine": "OTHER-PC", "beat": i}).to_string()).unwrap();
                std::thread::sleep(Duration::from_millis(20));
            }
        });
        assert_eq!(b.call("backup_run", json!({"sources": [b.env.text("s")]})).error.unwrap(), "busy");
        stop.store(true, Ordering::Relaxed);
        t.join().unwrap();
    }
    fs::write(&lock, "").unwrap();
    // a second program, which holds the lock as the system gives it
    let other = Env::with("lock2", small());
    let slow = Hooks { block: 4096, ..small() };
    let mut b = b;
    b.env.again(slow);
    b.env.write("s/big", &data(1, 3_000_000));
    let (job, sink) = b.env.job(b.args(json!({"sources": [b.env.text("s")], "limit": 2_000_000})));
    std::thread::scope(|s| {
        let run = s.spawn(|| b.env.run_job("backup_run", &job, &sink));
        while !run.is_finished() && !sink.events().iter().any(|e| e["phase"] == "read") {
            std::thread::sleep(Duration::from_millis(5));
        }
        let args = json!({"store": b.env.text("store"), "sources": [b.env.text("s")]});
        assert_eq!(other.call("backup_run", args.clone()).error.unwrap(), "busy");
        assert_eq!(other.call("backup_prune", json!({"store": b.env.text("store"), "keep": {"last": 1}})).error.unwrap(), "busy");
        // reads wait for nobody
        assert_eq!(other.call("backup_list", json!({"store": b.env.text("store")})).rows().len(), 2);
        let done = run.join().unwrap();
        assert_eq!(done.done["complete"], true);
        assert!(done.events.iter().filter(|e| e["event"] == "progress").all(|e| e["total"].is_u64() && e["left_ms"].is_u64() && e["files"].is_u64() && e["file"].is_string()));
        assert_eq!(other.call("backup_run", args).done["complete"], true);
    });
}

#[test]
fn a_stop_at_each_point() {
    let b = Backup::new("stop", small());
    for i in 0..60 {
        b.env.write(&format!("s/{}/{i}", i % 7), &data(i, 20_000));
    }
    let first = b.run();
    let tree = scan(&b.env.path("s"));
    let mut dice = Dice(1);
    for round in 0..15u64 {
        for i in 0..20 {
            b.env.write(&format!("s/{}/{i}", i % 7), &data(1000 + round * 100 + i, 20_000));
        }
        for (op, args) in [
            ("backup_run", json!({"sources": [b.env.text("s")], "full_read": true})),
            ("backup_restore", json!({"version": first, "to": b.env.text(&format!("o{round}"))})),
            ("backup_check", json!({"read": "all"})),
            ("backup_diff", json!({"a": first, "b": first})),
        ] {
            let (job, sink) = b.env.job(b.args(args));
            let stop = job.stop.clone();
            let wait = Duration::from_micros(dice.next(60_000));
            let a = std::thread::scope(|s| {
                s.spawn(move || {
                    std::thread::sleep(wait);
                    stop.store(true, Ordering::Relaxed);
                });
                b.env.run_job(op, &job, &sink)
            });
            assert!(a.error.is_none() || a.error.as_deref() == Some("stopped"), "{op}: {:?}", a.error);
        }
        let out = b.env.path(&format!("o{round}/s"));
        if out.exists() {
            for (p, x) in scan(&out).iter().filter(|x| x.1.0 == 'f') {
                assert_eq!(x.2, tree[p].2, "{p}");
            }
        }
    }
    b.sound();
    assert_eq!(b.restored(&first, "last"), tree);
    assert_eq!(fs::read_dir(b.env.path("jobs")).unwrap().flatten().filter(|e| e.file_name().to_string_lossy().starts_with("restore-")).count(), 0);
}

/// A stop after each file that a run writes, one after the other. The record of a version in a pack without the file of the version is work
/// for a repair, so a stop must never leave it.
fn stop_after_each_file(name: &str, pack: usize, size: usize) {
    /// The files until the stop, and the stop of the job.
    type Point = Option<(u32, Arc<AtomicBool>)>;
    let point: Arc<Mutex<Point>> = Arc::default();
    let at = point.clone();
    let written = move |_: &Path| {
        if let Some((n, stop)) = at.lock().unwrap().as_mut() {
            *n -= 1;
            if *n == 0 {
                stop.store(true, Ordering::Relaxed);
            }
        }
    };
    let b = Backup::new(name, Hooks { pack: Some(pack), written: Some(Arc::new(written)), ..small() });
    b.env.write("s/a", &data(0, size));
    b.run();
    for n in 1..100 {
        b.env.write("s/a", &data(u64::from(n), size));
        let (job, sink) = b.env.job(b.args(json!({"sources": [b.env.text("s")], "full_read": true})));
        *point.lock().unwrap() = Some((n, job.stop.clone()));
        let a = b.env.run_job("backup_run", &job, &sink);
        *point.lock().unwrap() = None;
        println!("stop after file {n}: {:?}", a.error);
        b.sound();
        // the stop came too late: the version is there
        if a.error.is_none() {
            assert!(n > 2);
            assert_eq!(b.good("backup_list", json!({})).done["count"], 2);
            return;
        }
        assert_eq!(a.error.as_deref(), Some("stopped"));
    }
    panic!("no run came to its end");
}

#[test]
fn a_stop_after_the_record() {
    stop_after_each_file("stop-record", 64 << 10, 200_000);
}

/// The record fills its pack before the last pack of the data is full.
#[test]
fn a_stop_after_a_full_pack_with_the_record() {
    stop_after_each_file("stop-full", 700, 100);
}

#[test]
fn browse_versions_and_differences() {
    let b = Backup::new("browse", small());
    for i in 0..30 {
        age(&b.env.write(&format!("s/many/f{i:02}"), &data(i, 100)), i);
    }
    age(&b.env.write("s/doc.txt", b"one"), 1);
    b.env.write("s/old/deep/x", b"x");
    let v1 = b.run();
    age(&b.env.write("s/doc.txt", b"two!"), 2);
    let v2 = b.run();
    let v3 = b.run();
    fs::remove_dir_all(b.env.path("s/old")).unwrap();
    fs::remove_file(b.env.path("s/doc.txt")).unwrap();
    age(&b.env.path("s/many/f03"), 77);
    b.env.write("s/new/y", b"yy");
    let v4 = b.run();

    let list = b.good("backup_list", json!({}));
    let ids: Vec<&str> = list.rows().iter().map(|r| r["version"].as_str().unwrap()).collect();
    assert_eq!(ids, [&v4, &v3, &v2, &v1]);
    assert_eq!((&list.rows()[3]["files"], &list.rows()[3]["folders"], &list.rows()[0]["bytes"]), (&json!(32), &json!(4), &json!(3002)));
    assert_eq!((&list.done["count"], &list.done["encrypted"]), (&json!(4), &json!(false)));

    let top = b.good("backup_browse", json!({"version": v1}));
    assert_eq!((top.rows().len(), &top.rows()[0]["path"], &top.rows()[0]["count"], &top.rows()[0]["size"]), (1, &json!(b.env.text("s")), &json!(32), &json!(3004)));
    let sub = b.good("backup_browse", json!({"version": v1, "path": b.env.text("s")}));
    let names: Vec<&str> = sub.rows().iter().map(|r| r["name"].as_str().unwrap()).collect();
    assert_eq!(names, ["doc.txt", "many", "old"]);
    assert_eq!((&sub.rows()[0]["time"], &sub.rows()[0]["kind"], &sub.rows()[0]["path"]), (&json!(1_600_000_001_000u64), &json!("file"), &json!(b.env.text("s/doc.txt"))));
    let page = b.good("backup_browse", json!({"version": v1, "path": b.env.text("s/many"), "from": 28, "count": 10}));
    assert_eq!((page.rows().len(), &page.done["total"], &page.rows()[0]["name"]), (2, &json!(30), &json!("f28")));
    #[cfg(windows)]
    {
        let other = b.env.text("s/many").to_uppercase().replace('\\', "/");
        assert_eq!(b.good("backup_browse", json!({"version": v1, "path": other})).done["path"], json!(b.env.text("s/many")));
    }
    assert_eq!(b.call("backup_browse", json!({"version": v1, "path": b.env.text("s/none")})).error.unwrap(), "gone");
    assert_eq!(b.call("backup_browse", json!({"version": v1, "count": 1001})).error.unwrap(), "protocol");
    assert_eq!(b.call("backup_browse", json!({"version": "../x"})).error.unwrap(), "protocol");

    let h = b.good("backup_versions", json!({"path": b.env.text("s/doc.txt")}));
    let got: Vec<(&str, &str)> = h.rows().iter().map(|r| (r["version"].as_str().unwrap(), r["state"].as_str().unwrap())).collect();
    assert_eq!(got, [(v4.as_str(), "deleted"), (&v2, "changed"), (&v1, "new")]);
    assert_eq!(h.rows()[1]["size"], 4);

    let d = b.good("backup_diff", json!({"a": v1, "b": v4}));
    let mut got: Vec<String> = d.rows().iter().map(|r| format!("{} {}", r["state"].as_str().unwrap(), r["path"].as_str().unwrap().replace(&b.env.text("s"), "").replace('\\', "/"))).collect();
    got.sort();
    assert_eq!(got, ["attributes /many/f03", "deleted /doc.txt", "deleted /old", "deleted /old/deep", "deleted /old/deep/x", "new /new", "new /new/y"]);
    assert_eq!((&d.done["deleted"], &d.done["new"], &d.done["changed"], &d.done["attributes"], &d.done["total"], &d.done["bytes"]), (&json!(4), &json!(2), &json!(0), &json!(1), &json!(7), &json!(2)));
    assert!(b.good("backup_diff", json!({"a": v2, "b": v3})).rows().is_empty());
    assert_eq!(b.good("backup_diff", json!({"a": v1, "b": v4, "from": 5, "count": 5})).rows().len(), 2);

    // one file, one folder, and what is not there
    let r = b.good("backup_restore", json!({"version": v1, "paths": [b.env.text("s/doc.txt"), b.env.text("s/old"), b.env.text("s/old/deep/x"), b.env.text("s/no")], "to": b.env.text("o")}));
    assert_eq!((&r.done["files"], &r.done["folders"], &r.done["failed"]), (&json!(2), &json!(2), &json!(1)));
    assert_eq!((b.env.read("o/doc.txt"), b.env.read("o/old/deep/x")), (b"one".to_vec(), b"x".to_vec()));
    // to the old place
    let r = b.good("backup_restore", json!({"version": v1, "paths": [b.env.text("s/doc.txt"), b.env.text("s/old/deep/x")]}));
    assert_eq!((&r.done["files"], &r.done["failed"]), (&json!(2), &json!(0)));
    assert_eq!((b.env.read("s/doc.txt"), b.env.read("s/old/deep/x")), (b"one".to_vec(), b"x".to_vec()));
    assert!(b.env.call("backup_close", json!({})).error.is_none());
}

#[test]
fn conflicts_of_a_restore() {
    let b = Backup::new("conflict", small());
    age(&b.env.write("s/a.txt", b"backup"), 100);
    age(&b.env.write("s/same", b"same"), 100);
    b.env.write("s/kind", b"file");
    let v = b.run();
    let reset = || {
        age(&b.env.write("o/s/a.txt", b"mine"), 200);
        age(&b.env.write("o/s/same", b"same"), 100);
        b.env.write("o/s/kind/inner", b"x");
    };
    for (rule, a, files, skipped, failed) in [("skip", "mine", 0, 2, 0), ("replace", "backup", 2, 0, 1), ("newer", "mine", 0, 1, 1), ("different", "backup", 1, 0, 1)] {
        reset();
        let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("o"), "conflict": rule}));
        assert_eq!((&r.done["files"], &r.done["skipped"], &r.done["failed"]), (&json!(files), &json!(skipped), &json!(failed)), "{rule}: {}", r.done);
        assert_eq!(b.env.read("o/s/a.txt"), a.as_bytes(), "{rule}");
        assert_eq!(b.env.read("o/s/kind/inner"), b"x");
    }
    reset();
    for again in [false, true] {
        let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
        assert_eq!(r.done["renamed"], if again { 0 } else { 2 });
        assert_eq!((b.env.read("o/s/a.txt"), b.env.read("o/s/a (2).txt"), b.env.read("o/s/kind (2)")), (b"mine".to_vec(), b"backup".to_vec(), b"file".to_vec()));
        assert!(!b.env.exists("o/s/a (3).txt"));
    }
}

/// Each source has its name in the version, also a file. The bytes can come from a shadow copy.
#[test]
fn a_file_as_a_source_and_a_shadow_copy() {
    let b = Backup::new("single", small());
    b.env.write("live/docs/a.txt", b"now");
    b.env.write("live/one.txt", b"one now");
    b.env.write("shadow/docs/a.txt", b"a moment ago");
    b.env.write("shadow/one.txt", b"one ago");
    let sources = json!([b.env.text("live/docs"), b.env.text("live/one.txt")]);
    let shadow = json!([{"volume": b.env.text("live"), "path": b.env.text("shadow")}]);
    let v = b.good("backup_run", json!({"sources": sources, "shadow": shadow})).done;
    assert_eq!((&v["files"], &v["complete"]), (&json!(2), &json!(true)));
    let top = b.good("backup_browse", json!({"version": v["version"]}));
    let paths: Vec<&str> = top.rows().iter().map(|r| r["path"].as_str().unwrap()).collect();
    assert_eq!(paths, [b.env.text("live/docs"), b.env.text("live/one.txt")]);
    b.good("backup_restore", json!({"version": v["version"], "to": b.env.text("o")}));
    assert_eq!((b.env.read("o/docs/a.txt"), b.env.read("o/one.txt")), (b"a moment ago".to_vec(), b"one ago".to_vec()));
    // to the old place: the source that is a file, and the source that is away
    fs::remove_dir_all(b.env.path("live")).unwrap();
    let r = b.good("backup_restore", json!({"version": v["version"]}));
    assert_eq!((&r.done["files"], &r.done["failed"]), (&json!(2), &json!(0)), "{:?}", r.rows());
    assert_eq!((b.env.read("live/docs/a.txt"), b.env.read("live/one.txt")), (b"a moment ago".to_vec(), b"one ago".to_vec()));
    // a filter works for the name of a source that is a file
    let f = b.good("backup_run", json!({"sources": [b.env.text("live/one.txt")], "filters": {"include": ["*.jpg"]}})).done;
    assert_eq!(f["files"], 0);
}

/// Another drive can have the letter of the drive with the backup.
#[test]
fn the_store_of_another_drive() {
    let b = Backup::new("id", small());
    b.env.write("s/a", b"x");
    let id = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done["store_id"].clone();
    assert_eq!(b.good("backup_list", json!({"store_id": id})).done["store_id"], id);
    assert_eq!(b.good("backup_browse", json!({"store_id": id, "version": b.run()})).rows().len(), 1);
    fs::rename(b.env.path("store"), b.env.path("away")).unwrap_or_else(|_| {
        b.env.call("backup_close", json!({}));
        fs::rename(b.env.path("store"), b.env.path("away")).unwrap();
    });
    let args = json!({"sources": [b.env.text("s")], "store_id": id});
    assert_eq!(b.call("backup_run", args.clone()).error.unwrap(), "gone");
    fs::create_dir(b.env.path("store")).unwrap();
    assert_eq!(b.call("backup_run", args.clone()).error.unwrap(), "not_store");
    assert_eq!(fs::read_dir(b.env.path("store")).unwrap().count(), 0);
    b.run();
    for (op, more) in [("backup_run", args), ("backup_prune", json!({"store_id": id, "keep": {"last": 1}})), ("backup_list", json!({"store_id": id})), ("backup_versions", json!({"store_id": id, "path": b.env.text("s/a")}))] {
        assert_eq!(b.call(op, more).error.unwrap(), "other_store", "{op}");
    }
}

#[test]
fn a_pause() {
    let b = Backup::new("pause", small());
    for i in 0..50 {
        b.env.write(&format!("s/{i}"), &data(i, 50_000));
    }
    let (job, sink) = b.env.job(b.args(json!({"sources": [b.env.text("s")]})));
    job.control.paused.store(true, Ordering::Relaxed);
    std::thread::scope(|s| {
        let run = s.spawn(|| b.env.run_job("backup_run", &job, &sink));
        // no check before the end of the pause: a failure would leave the run in its pause
        let until = std::time::Instant::now() + Duration::from_secs(60);
        while !sink.events().iter().any(|e| e["phase"] == "paused") && std::time::Instant::now() < until {
            std::thread::sleep(Duration::from_millis(10));
        }
        std::thread::sleep(Duration::from_millis(300));
        let (early, last) = (run.is_finished(), sink.events().last().unwrap()["phase"].clone());
        job.control.paused.store(false, Ordering::Relaxed);
        assert_eq!(run.join().unwrap().done["files"], 50);
        assert_eq!((early, last), (false, json!("paused")));
    });
}

/// The new name of one file is the name of another file of the version.
#[test]
fn new_names_that_meet() {
    let b = Backup::new("meet", small());
    b.env.write("s/a.txt", b"first");
    b.env.write("s/a (2).txt", b"the second");
    b.env.write("s/a (3).txt", b"the third one");
    let v = b.run();
    b.env.write("o/s/a.txt", b"mine");
    let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
    assert_eq!((&r.done["files"], &r.done["failed"]), (&json!(3), &json!(0)), "{:?}", r.rows());
    let mut all: Vec<Vec<u8>> = scan(&b.env.path("o/s")).into_values().map(|x| x.2).collect();
    all.sort();
    assert_eq!(all, [b"first".to_vec(), b"mine".to_vec(), b"the second".to_vec(), b"the third one".to_vec()]);
}

/// The places that a run and a restore must not touch.
#[test]
fn stores_and_sources_in_each_other() {
    let b = Backup::new("inside", small());
    b.env.write("s/a", b"x");
    let own = json!({"store": b.env.text("s/backup"), "sources": [b.env.text("s")]});
    let one = b.env.call("backup_run", own.clone());
    assert_eq!((&one.done["files"], &one.done["complete"]), (&json!(1), &json!(true)));
    assert_eq!(one.codes(), ["store"]);
    assert_eq!(b.env.call("backup_run", own).done["files"], 1);
    for s in ["s/backup", "s/backup/packs"] {
        assert_eq!(b.env.call("backup_run", json!({"store": b.env.text("s/backup"), "sources": [b.env.text(s)]})).error.unwrap(), "inside");
    }
    let v = one.done["version"].clone();
    assert_eq!(b.env.call("backup_restore", json!({"store": b.env.text("s/backup"), "version": v, "to": b.env.text("s/backup/x")})).error.unwrap(), "inside");
    b.env.write("s/d/x", b"x");
    for two in [["s", "s/d"], ["s", "s"], ["s/d", "s"]] {
        assert_eq!(b.call("backup_run", json!({"sources": two.map(|t| b.env.text(t))})).error.unwrap(), "sources");
    }
    // a folder with files of the user is no place for a backup
    b.env.write("mine/file", b"x");
    let a = b.env.call("backup_run", json!({"store": b.env.text("mine"), "sources": [b.env.text("s")]}));
    assert_eq!(a.error.unwrap(), "not_store");
    assert_eq!(fs::read_dir(b.env.path("mine")).unwrap().count(), 1);
    for op in ["backup_list", "backup_check", "backup_repair"] {
        assert_eq!(b.env.call(op, json!({"store": b.env.text("mine")})).error.unwrap(), "not_store");
        assert_eq!(b.env.call(op, json!({"store": b.env.text("none")})).error.unwrap(), "gone");
    }
    assert_eq!(b.env.call("backup_prune", json!({"store": b.env.text("mine"), "keep": {"last": 1}})).error.unwrap(), "not_store");
}

#[test]
fn passwords() {
    let mut b = Backup::new("password", small());
    let text = b"a sentence that must not be readable in the store ".repeat(50);
    b.env.write("s/secret name.txt", &text);
    b.password = Some("right");
    let v = b.run();
    for f in b.files("") {
        let bytes = fs::read(&f).unwrap();
        for word in [&b"sentence that"[..], b"secret name"] {
            assert!(!bytes.windows(word.len()).any(|w| w == word), "{f:?}");
        }
    }
    for (p, code) in [(Some("wrong"), "password"), (None, "password")] {
        b.password = p;
        for (op, args) in [("backup_list", json!({})), ("backup_run", json!({"sources": [b.env.text("s")]})), ("backup_restore", json!({"version": v, "to": b.env.text("o")})), ("backup_prune", json!({"keep": {"last": 1}}))] {
            assert_eq!(b.call(op, args).error.unwrap(), code, "{op}");
        }
    }
    let open = json!({"store": b.env.text("open"), "sources": [b.env.text("s")]});
    b.env.call("backup_run", open.clone());
    let mut with = open;
    with["password"] = json!("x");
    assert_eq!(b.env.call("backup_run", with).error.unwrap(), "no_password");
}

#[test]
fn filters_and_empty_folders() {
    let b = Backup::new("filters", small());
    for f in ["a.jpg", "b.txt", "cache/c.jpg", "sub/d.jpg", "sub/big.jpg"] {
        b.env.write(&format!("s/{f}"), &data(1, if f.contains("big") { 5000 } else { 10 }));
    }
    fs::create_dir_all(b.env.path("s/empty/inner")).unwrap();
    let a = b.good("backup_run", json!({"sources": [b.env.text("s")], "filters": {"include": ["*.JPG"], "exclude": ["cache/"], "max_size": 100}}));
    let v = a.done["version"].as_str().unwrap().to_string();
    let tree = b.restored(&v, "o");
    assert_eq!(tree.keys().map(String::as_str).collect::<Vec<_>>(), ["/a.jpg", "/sub", "/sub/d.jpg"]);
    let v = b.run();
    assert!(b.restored(&v, "all").contains_key("/empty/inner"));
    for bad in [json!({"title": "x"}), json!([1]), json!({"include": 5})] {
        assert_eq!(b.call("backup_run", json!({"sources": [b.env.text("s")], "filters": bad})).error.unwrap(), "protocol");
    }
}

#[test]
fn a_prune_keeps_the_last_good_version() {
    let on = Arc::new(AtomicBool::new(false));
    let now = on.clone();
    let hooks = Hooks { read: Some(Arc::new(move |p, _, _| (now.load(Ordering::Relaxed) && p.ends_with("a")).then(|| std::io::ErrorKind::PermissionDenied.into()))), ..small() };
    let b = Backup::new("prune", hooks);
    b.env.write("s/b", b"b");
    let mut ids = Vec::new();
    for i in 0..3 {
        b.env.write("s/a", &data(i, 200_000));
        ids.push(b.run());
    }
    on.store(true, Ordering::Relaxed);
    for i in 3..6 {
        b.env.write("s/a", &data(i, 200_000));
        ids.push(b.good("backup_run", json!({"sources": [b.env.text("s")]})).done["version"].as_str().unwrap().into());
    }
    let before = scan(&b.env.path("store"));
    let dry = b.good("backup_prune", json!({"keep": {"last": 1}, "dry": true}));
    let act = |a: &Answer| -> Vec<(String, String)> { a.rows().iter().map(|r| (r["version"].as_str().unwrap().into(), r["action"].as_str().unwrap().into())).collect() };
    let mut want: Vec<(String, String)> = ids.iter().enumerate().map(|(i, v)| (v.clone(), if i == 5 || i == 2 { "keep" } else { "delete" }.to_string())).collect();
    want.reverse();
    assert_eq!(act(&dry), want);
    let mut after = scan(&b.env.path("store"));
    after.insert("/lock".into(), before["/lock"].clone());
    assert_eq!(after, before, "a dry run changed the store");
    // a change of the last good version needs more than a rule
    let named = b.good("backup_prune", json!({"versions": ids, "dry": true}));
    assert_eq!(named.rows().iter().find(|r| r["action"] == "keep").unwrap()["version"], json!(ids[2]));
    assert_eq!(named.done["kept"], 1);
    let real = b.good("backup_prune", json!({"keep": {"last": 1}}));
    assert_eq!(act(&real), want);
    let (freed, guess) = (real.done["freed"].as_i64().unwrap(), dry.done["freed"].as_i64().unwrap());
    assert!(freed > 390_000 && (freed - guess).abs() < 5000, "{freed} {guess}");
    assert_eq!(b.restored(&ids[2], "o")["/a"].2, data(2, 200_000));
    assert_eq!(b.check(json!("all")).done["result"], "ok");
    // a repair does not bring them back
    b.good("backup_repair", json!({}));
    assert_eq!(b.good("backup_list", json!({})).rows().len(), 2);
    // the good version is damaged: an older one takes its place. Here nothing is good, so all stay
    for bad in [json!({}), json!({"keep": {"last": 0}}), json!({"keep": {"last": 1}, "versions": []}), json!({"keep": {"x": 1}})] {
        assert_eq!(b.call("backup_prune", bad).error.unwrap(), "protocol");
    }
    assert_eq!(b.call("backup_prune", json!({"versions": ["00000001-00000000"]})).error.unwrap(), "gone");
}

/// Nobody knows what a version with a damaged file needs. Only the user removes it.
#[test]
fn a_damaged_version_in_a_prune() {
    let b = Backup::new("prune-damaged", small());
    b.env.write("s/a", &data(1, 100_000));
    let one = b.run();
    b.env.write("s/a", &data(2, 100_000));
    let two = b.run();
    change(&b.env.path(&format!("store/versions/{one}.cqv")), |x| x[300] ^= 1);
    let before = b.files("packs");
    assert_eq!(b.call("backup_prune", json!({"keep": {"last": 1}})).error.unwrap(), "damaged");
    assert_eq!(b.files("packs"), before);
    let p = b.good("backup_prune", json!({"versions": [one]}));
    assert_eq!((&p.done["kept"], &p.done["deleted"]), (&json!(1), &json!(1)));
    assert!(p.done["freed"].as_u64().unwrap() > 90_000);
    assert_eq!(b.good("backup_repair", json!({})).done["versions_restored"], 0);
    assert_eq!(b.check(json!("all")).done["result"], "ok");
    assert_eq!(b.restored(&two, "o")["/a"].2, data(2, 100_000));
}

/// The rules look at each name alone.
#[test]
fn names_of_backups() {
    let b = Backup::new("names", small());
    b.env.write("s/a", b"x");
    b.env.write("t/b", b"y");
    for name in ["one", "two", "one", "two"] {
        let s = if name == "one" { "s" } else { "t" };
        b.good("backup_run", json!({"sources": [b.env.text(s)], "name": name}));
    }
    assert_eq!(b.good("backup_list", json!({"name": "one"})).rows().len(), 2);
    let p = b.good("backup_prune", json!({"keep": {"last": 1}, "name": "one"}));
    assert_eq!((&p.done["kept"], &p.done["deleted"]), (&json!(3), &json!(1)));
    // a file that only one of the names has
    let h = b.good("backup_versions", json!({"path": b.env.text("t/b")}));
    assert_eq!(h.rows().len(), 1);
}

/// A folder with more items than one block of a list has.
#[test]
fn a_folder_with_many_files() {
    let b = Backup::new("many", Hooks { pack: Some(1 << 20), ..small() });
    fs::create_dir_all(b.env.path("s/d")).unwrap();
    for i in 0..5000 {
        let p = b.env.path(&format!("s/d/file number {i:05}"));
        fs::write(&p, data(i, 40)).unwrap();
        age(&p, i);
    }
    let v = b.run();
    b.env.write("s/d/file number 02500x", b"new");
    let two = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
    assert_eq!(two["read_files"], 1);
    let d = b.good("backup_diff", json!({"a": v, "b": two["version"]}));
    assert_eq!(d.rows().len(), 1);
    let last = b.good("backup_browse", json!({"version": v, "path": b.env.text("s/d"), "from": 4999, "count": 1000}));
    assert_eq!(last.rows()[0]["name"], "file number 04999");
    assert_eq!(b.restored(&v, "o").len(), 5001);
    // not the whole list again. The size of a block is a matter of chance, so one change can need two or three large blocks, but not each change
    let mut new = vec![two["new_bytes"].as_u64().unwrap()];
    for at in ["01000", "04000"] {
        b.env.write(&format!("s/d/file number {at}x"), b"new");
        new.push(b.good("backup_run", json!({"sources": [b.env.text("s")]})).done["new_bytes"].as_u64().unwrap());
    }
    assert!(*new.iter().min().unwrap() < 300_000, "{new:?}");
}

#[test]
fn a_link_is_not_a_way() {
    let b = Backup::new("links", small());
    b.env.write("outside/keep", b"outside");
    b.env.write("s/real/f", b"f");
    if !link(&b.env.path("outside"), &b.env.path("s/way")) {
        return;
    }
    let v = b.run();
    let a = b.good("backup_browse", json!({"version": v, "path": b.env.text("s")}));
    let row = a.rows().iter().find(|r| r["name"] == "way").copied().cloned().unwrap();
    assert_eq!(row["kind"], "link");
    assert!(row["target"].as_str().unwrap().contains("outside"));
    let tree = b.restored(&v, "o");
    assert_eq!(tree["/way"].0, 'l');
    assert!(!tree.contains_key("/way/keep"));
    // a link in the place of a folder: nothing goes through it
    fs::create_dir_all(b.env.path("t/s")).unwrap();
    assert!(link(&b.env.path("outside"), &b.env.path("t/s/real")));
    let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("t"), "conflict": "replace"}));
    assert_eq!(r.done["failed"], 1, "{:?}", r.rows());
    assert!(!b.env.exists("outside/f"));
    // also not for the old place
    fs::remove_dir_all(b.env.path("s/real")).unwrap();
    assert!(link(&b.env.path("outside"), &b.env.path("s/real")));
    let r = b.good("backup_restore", json!({"version": v, "paths": [b.env.text("s/real/f")], "conflict": "replace"}));
    assert_eq!(r.done["failed"], 1);
    assert!(!b.env.exists("outside/f"));
    // links in the store
    let packs = b.env.path("store/packs");
    let moved = b.env.path("elsewhere");
    let first = fs::read_dir(&packs).unwrap().next().unwrap().unwrap().path();
    b.env.call("backup_close", json!({}));
    fs::rename(&first, &moved).unwrap();
    assert!(link(&moved, &first));
    let c = b.check(json!("index"));
    assert_eq!(c.done["result"], "damaged");
}

/// A junction on Windows (it needs no rights), a symbolic link on Linux.
fn link(target: &Path, at: &Path) -> bool {
    #[cfg(windows)]
    return std::process::Command::new("cmd").args(["/c", "mklink", "/J"]).arg(at).arg(target).output().is_ok_and(|o| o.status.success());
    #[cfg(unix)]
    return std::os::unix::fs::symlink(target, at).is_ok();
}

#[cfg(windows)]
mod windows {
    use super::*;
    use std::ffi::OsString;
    use std::os::windows::ffi::OsStringExt;
    use std::os::windows::fs::MetadataExt;

    fn long(p: &Path) -> PathBuf {
        PathBuf::from(format!("\\\\?\\{}", p.display()))
    }

    #[test]
    fn names_that_are_not_usual() {
        let b = Backup::new("odd", small());
        let root = long(&b.env.path("s"));
        // 40 folders of 100 letters: a path of more than 4,000 letters
        let mut deep = root.clone();
        for i in 0..40 {
            deep.push(format!("{i:02}{}", "x".repeat(98)));
        }
        fs::create_dir_all(&deep).unwrap();
        fs::write(deep.join("end"), b"deep").unwrap();
        for n in ["dot.", "space ", "nul", "\u{1F600}"] {
            fs::write(root.join(n), n).unwrap();
        }
        let lone = OsString::from_wide(&[0x61, 0xD800, 0x62]);
        fs::write(root.join(&lone), b"lone").unwrap();
        fs::create_dir(root.join(OsString::from_wide(&[0xDC00]))).unwrap();
        fs::write(root.join(OsString::from_wide(&[0xDC00])).join("in"), b"in").unwrap();
        let v = b.run();
        let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
        assert_eq!(r.done["failed"], 0, "{:?}", r.rows());
        let out = long(&b.env.path("o/s"));
        assert_eq!(fs::read(out.join(&lone)).unwrap(), b"lone");
        assert_eq!(fs::read(out.join(OsString::from_wide(&[0xDC00])).join("in")).unwrap(), b"in");
        for n in ["dot.", "space ", "nul", "\u{1F600}"] {
            assert_eq!(fs::read(out.join(n)).unwrap(), n.as_bytes());
        }
        assert_eq!(fs::read(out.join(deep.strip_prefix(&root).unwrap()).join("end")).unwrap(), b"deep");
        // a name that JSON can't have goes as bytes
        let rows = b.good("backup_browse", json!({"version": v, "path": b.env.text("s")}));
        let odd: Vec<Value> = rows.rows().iter().filter(|r| !r["raw"].is_null()).map(|r| json!({"raw": r["raw"]})).collect();
        assert_eq!(odd.len(), 2);
        let r = b.good("backup_restore", json!({"version": v, "paths": odd, "to": b.env.text("p")}));
        assert_eq!((&r.done["files"], &r.done["folders"], &r.done["failed"]), (&json!(2), &json!(1), &json!(0)));
        assert_eq!(fs::read(long(&b.env.path("p")).join(&lone)).unwrap(), b"lone");
        // the case of a name
        fs::write(root.join("Name"), b"n").unwrap();
        b.run();
        fs::rename(root.join("Name"), root.join("nAME")).unwrap();
        let v = b.run();
        let rows = b.good("backup_browse", json!({"version": v, "path": b.env.text("s")}));
        assert!(rows.rows().iter().any(|r| r["name"] == "nAME") && !rows.rows().iter().any(|r| r["name"] == "Name"));
        // the paths are too long for the clean-up of the other tests
        let dir = long(&b.env.dir);
        drop(b);
        let _ = fs::remove_dir_all(&dir);
        assert!(!dir.exists());
    }

    #[test]
    fn streams_attributes_and_times() {
        let b = Backup::new("streams", small());
        let p = b.env.write("s/f", b"main");
        fs::write(format!("{}:note", p.display()), b"a note").unwrap();
        fs::write(format!("{}:big", p.display()), data(1, 600_000)).unwrap();
        fs::write(format!("{}:folder note", b.env.text("s/d").replace("\\d", "")), b"of the folder").unwrap();
        fs::create_dir(b.env.path("s/d")).unwrap();
        age(&p, 5);
        assert!(std::process::Command::new("attrib").args(["+h", "+r"]).arg(&p).status().unwrap().success());
        assert!(std::process::Command::new("attrib").arg("+h").arg(b.env.path("s/d")).status().unwrap().success());
        let v = b.run();
        b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
        let o = b.env.text("o/s/f");
        assert_eq!((fs::read(format!("{o}:note")).unwrap(), fs::read(format!("{o}:big")).unwrap()), (b"a note".to_vec(), data(1, 600_000)));
        assert_eq!(fs::read(format!("{}:folder note", b.env.text("o/s"))).unwrap(), b"of the folder");
        let (x, y) = (fs::metadata(&p).unwrap(), fs::metadata(&o).unwrap());
        assert_eq!((x.last_write_time(), x.creation_time(), x.file_attributes()), (y.last_write_time(), y.creation_time(), y.file_attributes()));
        assert!(fs::metadata(b.env.path("o/s/d")).unwrap().file_attributes() & 2 != 0);
        // a new stream gives the file a new time: the next run sees it
        assert!(std::process::Command::new("attrib").args(["-r", "-h"]).arg(&p).status().unwrap().success());
        let two = b.good("backup_run", json!({"sources": [b.env.text("s")]})).done;
        assert_eq!(two["read_files"], 0, "other attributes need no read");
        fs::write(format!("{}:note", p.display()), b"b note").unwrap();
        let v = b.run();
        b.good("backup_restore", json!({"version": v, "to": b.env.text("q")}));
        assert_eq!(fs::read(format!("{}:note", b.env.text("q/s/f"))).unwrap(), b"b note");
        // a target without streams tells what is missing
        let mut b = b;
        b.env.again(Hooks { volume: Some(Arc::new(|_, v| v.streams = false)), ..small() });
        let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("r")}));
        assert!(r.rows().iter().any(|r| r["code"] == "extra" && r["level"] == "warning"));
        // a replaced file can be read-only
        b.good("backup_restore", json!({"version": v, "to": b.env.text("o"), "conflict": "replace"}));
    }

    /// A file that a program holds, with the real error of Windows.
    #[test]
    fn a_file_in_use() {
        use std::os::windows::fs::OpenOptionsExt;
        let b = Backup::new("held", small());
        b.env.write("s/held", b"x");
        b.env.write("s/free", b"y");
        let held = fs::File::options().read(true).write(true).share_mode(0).open(b.env.path("s/held")).unwrap();
        let a = b.good("backup_run", json!({"sources": [b.env.text("s")]}));
        assert_eq!((&a.done["in_use"], &a.done["files"], &a.done["complete"]), (&json!(1), &json!(1), &json!(false)));
        drop(held);
        b.run();
    }
}

#[cfg(unix)]
mod linux {
    use super::*;
    use std::ffi::OsStr;
    use std::os::unix::ffi::OsStrExt;
    use std::os::unix::fs::{symlink, MetadataExt, PermissionsExt};

    #[test]
    fn names_modes_links_and_pipes() {
        let b = Backup::new("linux", small());
        let root = b.env.path("s");
        fs::create_dir_all(root.join("d")).unwrap();
        for n in [&b"a\xff\xfe"[..], b"a", b"A", b"a\nb", b"back\\slash", b"c:x", b" "] {
            fs::write(root.join(OsStr::from_bytes(n)), n).unwrap();
        }
        fs::set_permissions(root.join("a"), fs::Permissions::from_mode(0o4751)).unwrap();
        fs::set_permissions(root.join("d"), fs::Permissions::from_mode(0o2750)).unwrap();
        symlink("no/such/place", root.join("way")).unwrap();
        assert!(std::process::Command::new("mkfifo").arg(root.join("pipe")).status().unwrap().success());
        // the file system of the test folder can have no attributes
        let extra = std::process::Command::new("setfattr").args(["-n", "user.note", "-v", "hello"]).arg(root.join("A")).status().is_ok_and(|s| s.success());
        let a = b.good("backup_run", json!({"sources": [b.env.text("s")]}));
        assert_eq!((a.rows().len(), &a.done["files"], &a.done["links"]), (1, &json!(7), &json!(1)), "{:?}", a.rows());
        assert_eq!((a.codes(), &a.done["complete"]), (vec!["special".to_string()], &json!(true)));
        let v = a.done["version"].clone();
        let r = b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
        assert_eq!(r.done["failed"], 0, "{:?}", r.rows());
        fs::remove_file(root.join("pipe")).unwrap();
        let want = scan(&root);
        assert_eq!(scan(&b.env.path("o/s")).into_iter().map(|x| (x.0, x.1.2)).collect::<Vec<_>>(), want.into_iter().map(|x| (x.0, x.1.2)).collect::<Vec<_>>());
        let mode = |p: &str| fs::metadata(b.env.path(p)).unwrap().mode() & 0o7777;
        // a restore gives no program the rights of another user
        println!("modes {:o} {:o}", mode("o/s/a"), mode("o/s/d"));
        assert_eq!((mode("o/s/a") & 0o777, mode("o/s/d") & 0o777), (0o751, 0o750));
        if extra {
            let o = std::process::Command::new("getfattr").args(["--only-values", "-n", "user.note"]).arg(b.env.path("o/s/A")).output().unwrap();
            assert_eq!(o.stdout, b"hello");
        }
        println!("extended attributes: {extra}");
    }
}

/// The most memory that this process had, in MiB.
fn peak() -> u64 {
    #[cfg(windows)]
    let text = {
        let script = format!("(Get-Process -Id {}).PeakWorkingSet64 / 1KB", std::process::id());
        String::from_utf8(std::process::Command::new("powershell").args(["-NoProfile", "-Command", &script]).output().unwrap().stdout).unwrap()
    };
    #[cfg(unix)]
    let text = fs::read_to_string("/proc/self/status").unwrap().lines().find_map(|l| l.strip_prefix("VmHWM:")).unwrap().replace("kB", "");
    text.trim().parse::<f64>().unwrap() as u64 / 1024
}

/// `cargo test --release --test backup -- --ignored --nocapture`: 100,000 small files, with the times.
#[test]
#[ignore]
fn a_hundred_thousand_files() {
    let b = Backup::new("100k", Hooks::default());
    for i in 0..100_000u64 {
        if i % 100 == 0 {
            fs::create_dir_all(b.env.path(&format!("s/{}/{}", i / 10_000, i / 100 % 100))).unwrap();
        }
        fs::write(b.env.path(&format!("s/{}/{}/{i}.txt", i / 10_000, i / 100 % 100)), data(i, 200 + (i * 37 % 6000) as usize)).unwrap();
    }
    std::thread::sleep(Duration::from_secs(4));
    for (op, args) in [
        ("backup_run", json!({"sources": [b.env.text("s")]})),
        ("backup_run", json!({"sources": [b.env.text("s")]})),
        ("backup_run", json!({"sources": [b.env.text("s")], "full_read": true})),
        ("backup_repair", json!({})),
        ("backup_list", json!({})),
        ("backup_check", json!({"read": "index"})),
        ("backup_check", json!({"read": "all"})),
    ] {
        let t = std::time::Instant::now();
        let a = b.good(op, args);
        println!("{op}: {:.1} s, peak {} MiB {}", t.elapsed().as_secs_f64(), peak(), a.done);
    }
    let v = b.good("backup_list", json!({})).rows()[0]["version"].as_str().unwrap().to_string();
    let t = std::time::Instant::now();
    let a = b.good("backup_restore", json!({"version": v, "to": b.env.text("o")}));
    println!("backup_restore: {:.1} s, peak {} MiB {}", t.elapsed().as_secs_f64(), peak(), a.done);
    assert_eq!(a.done["files"], 100_000);
}

/// The old place of the first source can't be there: the other source still comes back.
#[test]
fn a_restore_when_the_first_old_place_is_away() {
    let b = Backup::new("firstaway", small());
    b.env.write("p/a/one", b"1");
    b.env.write("q/two", b"2");
    let v = b.good("backup_run", json!({"sources": [b.env.text("p/a"), b.env.text("q")]})).done["version"].clone();
    fs::remove_dir_all(b.env.path("p")).unwrap();
    fs::remove_dir_all(b.env.path("q")).unwrap();
    b.env.write("p", b"a file");
    let r = b.good("backup_restore", json!({"version": v}));
    assert_eq!((&r.done["files"], &r.done["failed"]), (&json!(1), &json!(1)), "{:?} {}", r.rows(), r.done);
    assert_eq!(b.env.read("q/two"), b"2");
}
