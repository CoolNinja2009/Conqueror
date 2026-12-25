//! `wipe_free`, `wipe_plan` and `wipe_files` of `ConquerorDisk copy`, in temporary folders. No test fills a drive: the free space is a
//! number that the test gives, or the request has a limit.
//!
//! Each engine of these tests has a fence: `wipe_files` refuses all items outside of the temporary folder of the test. The places of the
//! real system go only to `wipe_plan`, which reads.
mod copy_common;

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex};

use conqueror_disk::copy::Hooks;
use conqueror_disk::sys::copy as sys;
use copy_common::*;
use serde_json::{json, Value};

const MIB: u64 = 1 << 20;

/// An engine that can wipe only inside of its own temporary folder.
fn fenced(name: &str, hooks: Hooks) -> Env {
    let mut e = Env::new(name);
    again(&mut e, hooks);
    e
}
fn again(e: &mut Env, hooks: Hooks) {
    let fence = Some(e.dir.clone());
    e.again(Hooks { fence, ..hooks });
}
fn paths(e: &Env, list: &[&str]) -> Value {
    json!(list.iter().map(|p| e.text(p)).collect::<Vec<_>>())
}
fn with(mut a: Value, b: Value) -> Value {
    for (k, v) in b.as_object().unwrap() {
        a[k] = v.clone();
    }
    a
}
/// The run of a plan. All paths must be in the folder of the test, and the engine must have its fence.
fn run(e: &Env, args: Value) -> Answer {
    assert!(e.copier.hooks.fence.as_ref() == Some(&e.dir));
    for p in args["paths"].as_array().unwrap() {
        assert!(Path::new(p.as_str().unwrap()).starts_with(&e.dir), "{p} is not in the folder of the test");
    }
    e.call("wipe_files", args)
}
/// The plan and then the run.
fn wipe(e: &Env, args: Value) -> Answer {
    let p = e.call("wipe_plan", args.clone());
    assert_eq!(p.done["can_run"], true, "{:?} {:?}", p.done, p.events);
    run(e, with(args, json!({"plan": p.done["plan"]})))
}
/// (path, offset) of each write.
type Seen = Arc<Mutex<Vec<(PathBuf, u64)>>>;
fn watch() -> (Hooks, Seen) {
    let seen: Seen = Arc::default();
    let s = seen.clone();
    let write = Arc::new(move |p: &Path, at: u64| {
        s.lock().unwrap().push((p.to_path_buf(), at));
        None
    });
    (Hooks { write: Some(write), ..Default::default() }, seen)
}

#[test]
fn files_and_folders_go() {
    let (hooks, seen) = watch();
    let e = fenced("wipe", hooks);
    e.write("a.txt", b"secret");
    e.write("f/empty", b"");
    e.write("f/big.bin", &data(1, 3 * 1024 * 1024 + 17));
    e.write("f/deep/er/x", &data(2, 5000));
    fs::create_dir_all(e.path("f/nothing")).unwrap();
    e.write("keep.txt", b"stay");
    let args = json!({"paths": paths(&e, &["a.txt", "f", "f/big.bin"]), "method": "random", "passes": 2});
    let p = e.call("wipe_plan", args.clone());
    let n = |k: &str| p.done[k].as_u64();
    assert_eq!((n("files"), n("folders"), n("bytes"), n("refused")), (Some(4), Some(4), Some(6 + 3 * 1024 * 1024 + 17 + 5000), Some(0)), "{}", p.done);
    assert!(e.exists("a.txt") && seen.lock().unwrap().is_empty(), "a plan writes nothing");
    let a = wipe(&e, args);
    assert_eq!((a.done["result"].as_str(), a.done["files"].as_u64(), a.done["folders"].as_u64(), a.done["errors"].as_u64()), (Some("complete"), Some(4), Some(4), Some(0)), "{:?}", a.events);
    assert!(!e.exists("a.txt") && !e.exists("f"));
    assert_eq!(e.read("keep.txt"), b"stay");
    let mut names: Vec<String> = fs::read_dir(&e.dir).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    names.sort();
    assert_eq!(names, ["jobs", "keep.txt"], "no file with a random name stays");
    // each block got two passes
    let big = seen.lock().unwrap().iter().filter(|s| s.0.ends_with("big.bin")).count();
    assert_eq!(big, 8);
}

/// The new bytes are in the same file: a name outside of the list shows them.
#[test]
fn the_data_is_overwritten_in_place() {
    let after: Arc<Mutex<Vec<u8>>> = Arc::default();
    let mut e = fenced("wipe-place", Hooks::default());
    let p = e.write("x", &data(3, 20_000));
    fs::hard_link(&p, e.path("other")).unwrap();
    // when the second pass starts, the first one is in the file
    let (other, keep, count) = (e.path("other"), after.clone(), Mutex::new(0));
    let hook = Arc::new(move |_: &Path, at: u64| {
        let mut n = count.lock().unwrap();
        *n += u32::from(at == 0);
        if *n == 2 && at == 0 {
            *keep.lock().unwrap() = fs::read(&other).unwrap();
        }
        None
    });
    again(&mut e, Hooks { write: Some(hook), ..Default::default() });
    let args = json!({"paths": paths(&e, &["x"]), "method": "zeros", "passes": 2, "links": "all"});
    let a = wipe(&e, args);
    assert_eq!(a.done["result"], "complete", "{:?}", a.events);
    let bytes = after.lock().unwrap().clone();
    assert!(bytes.len() >= 20_000 && bytes.iter().all(|b| *b == 0), "{} bytes", bytes.len());
    assert!(!e.exists("x"));
    assert_eq!(e.read("other"), b"");
}

#[test]
fn hard_links() {
    let e = fenced("wipe-links", Hooks::default());
    let one = e.write("one", b"the same data");
    fs::hard_link(&one, e.path("two")).unwrap();
    fs::hard_link(&one, e.path("three")).unwrap();
    let p = e.call("wipe_plan", json!({"paths": paths(&e, &["one", "two"])}));
    assert_eq!((p.done["hard_links"].as_u64(), p.done["skipped"].as_u64(), p.done["can_run"].as_bool()), (Some(2), Some(2), Some(false)), "{}", p.done);
    assert_eq!(p.codes(), ["hard_link", "hard_link"]);
    assert_eq!(e.read("three"), b"the same data");
    // all names are in the list: nothing to ask
    let a = wipe(&e, json!({"paths": paths(&e, &["one", "two", "three"])}));
    assert_eq!((a.done["result"].as_str(), a.done["files"].as_u64()), (Some("complete"), Some(3)), "{:?}", a.events);
    assert!(!e.exists("one") && !e.exists("two") && !e.exists("three"));
}

#[cfg(windows)]
fn junction(target: &Path, at: &Path) {
    let ok = std::process::Command::new("cmd").args(["/c", "mklink", "/J"]).arg(at).arg(target).output().unwrap();
    assert!(ok.status.success(), "{ok:?}");
}
#[cfg(unix)]
fn junction(target: &Path, at: &Path) {
    std::os::unix::fs::symlink(target, at).unwrap();
}

/// A link goes, and its target stays.
#[test]
fn links_are_not_followed() {
    let e = fenced("wipe-junction", Hooks::default());
    e.write("outside/file", b"stay");
    e.write("f/x", b"go");
    junction(&e.path("outside"), &e.path("f/link"));
    junction(&e.path("outside"), &e.path("top"));
    let a = wipe(&e, json!({"paths": paths(&e, &["f", "top"])}));
    assert_eq!((a.done["result"].as_str(), a.done["links"].as_u64(), a.done["files"].as_u64()), (Some("complete"), Some(2), Some(1)), "{:?}", a.events);
    assert_eq!(e.read("outside/file"), b"stay");
    assert!(!e.exists("f") && !e.exists("top"));
    // a path through a link is a path to the real folder
    junction(&e.path("outside"), &e.path("again"));
    let p = e.call("wipe_plan", json!({"paths": paths(&e, &["again/file", "outside/file"])}));
    assert_eq!(p.done["files"], 1);
}

/// The real places of this PC. Only the plan runs: it reads. The engine here has no fence, because the fence would refuse them too.
#[test]
fn the_plan_refuses_the_places_of_the_system() {
    let e = Env::new("wipe-system");
    e.call("copy_jobs", json!({}));
    let root = e.dir.ancestors().last().unwrap().to_str().unwrap().to_string();
    let mut list = vec![root, e.text("jobs"), e.dir.to_str().unwrap().to_string()];
    if cfg!(windows) {
        for name in ["SystemRoot", "ProgramFiles", "ProgramFiles(x86)", "USERPROFILE", "LOCALAPPDATA"] {
            list.extend(std::env::var(name));
        }
        let win = std::env::var("SystemRoot").unwrap();
        list.push(format!("{win}\\System32\\drivers\\etc\\hosts"));
        list.push(win.to_lowercase());
        list.push(Path::new(&std::env::var("USERPROFILE").unwrap()).parent().unwrap().to_str().unwrap().into());
    } else {
        list.extend(["/etc", "/usr/bin", "/bin/sh", "/home", "/tmp"].map(String::from));
    }
    for p in &list {
        let a = e.call("wipe_plan", json!({"paths": [p]}));
        assert_eq!((a.done["refused"].as_u64(), a.done["can_run"].as_bool(), a.done["files"].as_u64()), (Some(1), Some(false), Some(0)), "{p}: {:?} {:?}", a.done, a.error);
        assert!(matches!(a.rows()[0]["why"].as_str(), Some("root" | "system")), "{p}");
    }
}

/// The run refuses what the plan refuses, and one refusal stops all of the work. The place of the system is a folder of the test.
#[test]
fn the_run_refuses_too() {
    let mut e = fenced("wipe-refuse", Hooks::default());
    e.write("x", b"stay");
    e.write("system/deep/file", b"stay");
    let protected = Some(e.path("system"));
    again(&mut e, Hooks { protected, ..Default::default() });
    for list in [&["system"][..], &["system/deep"], &["system/deep/file"], &["x", "system"]] {
        let args = json!({"paths": paths(&e, list)});
        let p = e.call("wipe_plan", args.clone());
        assert_eq!((p.done["refused"].as_u64(), p.done["can_run"].as_bool()), (Some(1), Some(false)), "{list:?}");
        let a = run(&e, with(args, json!({"plan": p.done["plan"]})));
        assert_eq!(a.error.as_deref(), Some("refused"), "{list:?}");
    }
    assert_eq!((e.read("x"), e.read("system/deep/file")), (b"stay".to_vec(), b"stay".to_vec()));
    // the fence of the tests works: the folder of the test itself is outside of it
    let p = e.call("wipe_plan", json!({"paths": [e.dir]}));
    assert_eq!(p.rows()[0]["why"], "fence");
}

#[test]
fn a_change_after_the_plan() {
    let e = fenced("wipe-change", Hooks::default());
    e.write("f/x", b"one");
    let args = json!({"paths": paths(&e, &["f"])});
    let plan = e.call("wipe_plan", args.clone()).done["plan"].clone();
    e.write("f/new", b"two");
    let a = run(&e, with(args.clone(), json!({"plan": plan})));
    assert_eq!(a.error.as_deref(), Some("changed"));
    assert!(e.exists("f/x") && e.exists("f/new"));
    // other choices need their own plan
    let plan = e.call("wipe_plan", args.clone()).done["plan"].clone();
    assert_eq!(run(&e, with(args.clone(), json!({"plan": plan, "passes": 2}))).error.as_deref(), Some("changed"));
    assert_eq!(run(&e, args).error.as_deref(), Some("protocol"));
}

#[test]
fn a_stop_and_a_write_error() {
    // a stop in the middle of the second file
    let mut e = fenced("wipe-stop", Hooks::default());
    for n in ["a", "b", "c"] {
        e.write(&format!("f/{n}"), &data(4, 3 << 20));
    }
    let args = json!({"paths": paths(&e, &["f"])});
    let plan = e.call("wipe_plan", args.clone()).done["plan"].clone();
    let (job, sink) = e.job(with(args, json!({"plan": plan})));
    let stop = job.stop.clone();
    let hook = move |p: &Path, at: u64| {
        if p.ends_with("b") && at > 0 {
            stop.store(true, Ordering::Relaxed);
        }
        None
    };
    again(&mut e, Hooks { write: Some(Arc::new(hook)), ..Default::default() });
    let a = e.run_job("wipe_files", &job, &sink);
    assert_eq!((a.done["result"].as_str(), a.done["files"].as_u64()), (Some("stopped"), Some(1)), "{:?} {:?}", a.done, a.error);
    assert!(!e.exists("f/a") && e.exists("f/b"));
    assert_eq!(e.read("f/c"), data(4, 3 << 20));
    assert_eq!(a.rows().iter().map(|r| (r["problem"].as_str().unwrap(), r["partial"].as_bool().unwrap())).collect::<Vec<_>>(), [("stopped", true)]);
    // a write error: the file stays, the others go
    let hook = |p: &Path, at: u64| (p.ends_with("b") && at > 0).then(|| std::io::Error::other("bad"));
    again(&mut e, Hooks { write: Some(Arc::new(hook)), ..Default::default() });
    let a = wipe(&e, json!({"paths": paths(&e, &["f"])}));
    assert_eq!((a.done["result"].as_str(), a.done["files"].as_u64(), a.done["errors"].as_u64(), a.done["folders_left"].as_u64()), (Some("not_complete"), Some(1), Some(1), Some(1)), "{:?}", a.events);
    assert!(e.exists("f/b") && !e.exists("f/c"));
}

/// On btrfs, ZFS and ReFS each write goes to a new place.
#[test]
fn a_file_system_that_never_writes_in_place() {
    let hook = |_: &Path, v: &mut sys::Volume| v.fs = if cfg!(windows) { "ReFS".into() } else { "btrfs".into() };
    let e = fenced("wipe-cow", Hooks { volume: Some(Arc::new(hook)), ..Default::default() });
    e.write("x", b"data");
    let args = json!({"paths": paths(&e, &["x"])});
    let p = e.call("wipe_plan", args.clone());
    assert_eq!((p.done["not_in_place"].as_u64(), p.done["skipped"].as_u64(), p.done["can_run"].as_bool()), (Some(1), Some(1), Some(false)), "{}", p.done);
    let a = wipe(&e, with(args, json!({"delete_anyway": true})));
    assert_eq!((a.done["result"].as_str(), a.done["delete_only"].as_u64(), a.done["files"].as_u64(), a.done["written"].as_u64()), (Some("complete"), Some(1), Some(0), Some(0)), "{:?}", a.events);
    assert!(!e.exists("x"));
}

#[cfg(windows)]
mod windows {
    use super::*;
    use std::collections::BTreeMap;

    /// The problems by the last name of their path.
    fn problems(a: &Answer) -> BTreeMap<String, String> {
        let name = |v: &Value| Path::new(v.as_str().unwrap()).file_name().map_or(String::new(), |n| n.to_string_lossy().into_owned());
        a.rows().iter().map(|r| (name(&r["path"]), r["problem"].as_str().unwrap().to_string())).collect()
    }
    fn tool(name: &str, args: &[&str]) -> bool {
        std::process::Command::new(name).args(args).output().is_ok_and(|o| o.status.success())
    }

    #[test]
    fn streams_and_read_only_files() {
        let (hooks, seen) = watch();
        let e = fenced("wipe-streams", hooks);
        e.write("f/x", b"main");
        fs::write(format!("{}:secret", e.text("f/x")), data(5, 9000)).unwrap();
        fs::write(format!("{}:note", e.text("f")), b"on the folder").unwrap();
        let mut perm = fs::metadata(e.path("f/x")).unwrap().permissions();
        perm.set_readonly(true);
        fs::set_permissions(e.path("f/x"), perm).unwrap();
        let args = json!({"paths": paths(&e, &["f"])});
        assert_eq!(e.call("wipe_plan", args.clone()).done["bytes"], 9004);
        let a = wipe(&e, args);
        assert_eq!(a.done["result"], "complete", "{:?}", a.events);
        assert!(!e.exists("f"));
        assert_eq!(seen.lock().unwrap().len(), 3);
    }

    #[test]
    fn files_that_move() {
        let e = fenced("wipe-moves", Hooks::default());
        for n in ["compressed", "sparse", "system", "plain"] {
            e.write(&format!("f/{n}"), &vec![b'a'; 200_000]);
        }
        assert!(tool("compact", &["/c", &e.text("f/compressed")]));
        assert!(tool("fsutil", &["sparse", "setflag", &e.text("f/sparse")]));
        assert!(tool("compact", &["/c", "/exe:xpress4k", &e.text("f/system")]));
        let args = json!({"paths": paths(&e, &["f"])});
        // a plan reads only: it must not change how the file is stored
        let stored = || {
            let o = std::process::Command::new("compact").arg(e.text("f/system")).output().unwrap();
            String::from_utf8_lossy(&o.stdout).into_owned()
        };
        let before = stored();
        assert!(!before.contains(" 1.0 "), "{before}");
        let p = e.call("wipe_plan", args.clone());
        assert_eq!(stored(), before);
        let want: BTreeMap<String, String> = ["compressed", "sparse", "system"].map(|n| (n.into(), "not_in_place".into())).into();
        assert_eq!(problems(&p), want, "{:?}", p.events);
        assert_eq!((p.done["files"].as_u64(), p.done["not_in_place"].as_u64(), p.done["skipped"].as_u64()), (Some(1), Some(3), Some(3)));
        let a = wipe(&e, args.clone());
        assert_eq!((a.done["result"].as_str(), a.done["files"].as_u64(), a.done["skipped"].as_u64()), (Some("not_complete"), Some(1), Some(3)), "{:?} {:?}", problems(&a), a.events);
        assert!(e.exists("f/compressed") && !e.exists("f/plain"));
        let a = wipe(&e, with(args, json!({"delete_anyway": true})));
        assert_eq!((a.done["result"].as_str(), a.done["delete_only"].as_u64()), (Some("complete"), Some(3)), "{:?}", a.events);
        assert!(!e.exists("f"));
    }

    #[test]
    fn a_file_in_use_stays() {
        use std::os::windows::fs::OpenOptionsExt;
        let e = fenced("wipe-use", Hooks::default());
        e.write("x", b"data");
        // a reader that permits no writer
        let open = fs::OpenOptions::new().read(true).share_mode(1).open(e.path("x")).unwrap();
        let a = wipe(&e, json!({"paths": paths(&e, &["x"])}));
        assert_eq!((a.done["result"].as_str(), a.rows()[0]["problem"].as_str(), a.rows()[0]["partial"].as_bool()), (Some("not_complete"), Some("in_use"), Some(false)), "{:?}", a.events);
        drop(open);
        assert_eq!(e.read("x"), b"data");
    }
}

/// All of these go to the plan or end before any work.
#[test]
fn wrong_requests() {
    let e = fenced("wipe-wrong", Hooks::default());
    e.write("x", b"1");
    let x = json!({"paths": paths(&e, &["x"])});
    for bad in [json!({}), json!({"paths": []}), json!({"paths": ["x"]})] {
        assert_eq!(e.call("wipe_plan", bad.clone()).error.as_deref(), Some("protocol"), "{bad}");
    }
    for bad in [json!({"passes": 0}), json!({"passes": 8}), json!({"method": "ones"}), json!({"links": "ask"}), json!({"force": true}), json!({"delete_anyway": 1})] {
        assert_eq!(e.call("wipe_plan", with(x.clone(), bad.clone())).error.as_deref(), Some("protocol"), "{bad}");
    }
    assert_eq!(e.call("wipe_free", json!({"root": e.text("x")})).error.as_deref(), Some("protocol"));
    assert_eq!(e.call("wipe_free", json!({"root": e.dir, "method": "test"})).error.as_deref(), Some("protocol"));
}

// ---- The free space

fn room(free: u64, system: bool) -> Hooks {
    Hooks { room: Some((free, system)), ..Default::default() }
}
fn records(e: &Env) -> usize {
    fs::read_dir(e.path("jobs")).into_iter().flatten().flatten().filter(|e| e.file_name().to_string_lossy().starts_with("wipe-")).count()
}
fn left(e: &Env) -> Vec<PathBuf> {
    fs::read_dir(e.path("v")).unwrap().flatten().map(|e| e.path()).collect()
}

/// The full free space of a small volume that the test plays.
#[test]
fn all_of_the_free_space() {
    for (method, name) in [("zeros", "NTFS"), ("random", "exFAT")] {
        let mut hooks = room(120 * MIB + 5000, false);
        hooks.volume = Some(Arc::new(move |_: &Path, v: &mut sys::Volume| v.fs = name.into()));
        let e = Env::with("free", hooks);
        e.write("v/mine", b"stay");
        let a = e.call("wipe_free", json!({"root": e.text("v"), "method": method}));
        if a.error.as_deref() == Some("remote") {
            return; // a file system in memory
        }
        let d = &a.done;
        assert_eq!((d["result"].as_str(), d["removed"].as_bool(), d["system"].as_bool(), d["free"].as_u64()), (Some("complete"), Some(true), Some(false), Some(120 * MIB + 5000)), "{d} {:?}", a.error);
        assert!(d["left"].as_u64().unwrap() < 640, "{d}");
        assert!(d["written"].as_u64().unwrap() >= 120 * MIB, "{d}");
        assert_eq!(d["small"].as_u64().unwrap() > 1000, name == "NTFS", "{d}");
        assert_eq!((left(&e), records(&e)), (vec![e.path("v/mine")], 0));
        let phases: Vec<&str> = a.events.iter().filter(|e| e["event"] == "progress").filter_map(|e| e["phase"].as_str()).collect();
        assert!(phases.contains(&"fill") && phases.last() == Some(&"remove"), "{phases:?}");
    }
}

#[test]
fn the_drive_of_the_running_system() {
    let e = Env::with("free-system", room((1 << 30) + 6 * MIB, true));
    fs::create_dir(e.path("v")).unwrap();
    let d = e.call("wipe_free", json!({"root": e.text("v")})).done;
    if d.is_null() {
        return; // a file system in memory
    }
    assert_eq!((d["result"].as_str(), d["written"].as_u64(), d["left"].as_u64(), d["small"].as_u64()), (Some("complete"), Some(6 * MIB), Some(1 << 30), Some(0)), "{d}");
    let e = Env::with("free-full", room(1 << 30, true));
    fs::create_dir(e.path("v")).unwrap();
    assert_eq!(e.call("wipe_free", json!({"root": e.text("v")})).error.as_deref(), Some("full"));
    assert_eq!((left(&e).len(), records(&e)), (0, 0));
}

/// The real volume of the temporary folder: 9 MiB, and no more.
#[test]
fn a_limit_on_a_real_volume() {
    let e = Env::new("free-limit");
    fs::create_dir(e.path("v")).unwrap();
    let a = e.call("wipe_free", json!({"root": e.text("v"), "limit": 9 * MIB, "method": "random"}));
    if a.error.as_deref() == Some("remote") {
        return; // a file system in memory
    }
    assert_eq!((a.done["result"].as_str(), a.done["written"].as_u64(), a.done["limited"].as_bool(), a.done["removed"].as_bool()), (Some("complete"), Some(9 * MIB), Some(true), Some(true)), "{:?} {:?}", a.done, a.error);
    assert_eq!((left(&e).len(), records(&e)), (0, 0));
}

#[test]
fn a_stop_removes_the_files() {
    let e = Env::with("free-stop", room(300 * MIB, false));
    fs::create_dir(e.path("v")).unwrap();
    let (job, sink) = e.job(json!({"root": e.text("v")}));
    let (stop, v) = (job.stop.clone(), e.path("v"));
    let t = std::thread::spawn(move || {
        for _ in 0..2000 {
            std::thread::sleep(std::time::Duration::from_millis(2));
            let inner = fs::read_dir(&v).unwrap().flatten().next();
            if inner.is_some_and(|f| fs::metadata(f.path().join("fill-00000000.tmp")).is_ok()) {
                break;
            }
        }
        stop.store(true, Ordering::Relaxed);
    });
    let a = e.run_job("wipe_free", &job, &sink);
    t.join().unwrap();
    if a.error.as_deref() == Some("remote") {
        return; // a file system in memory
    }
    assert_eq!((a.done["result"].as_str(), a.done["removed"].as_bool()), (Some("stopped"), Some(true)), "{:?} {:?}", a.done, a.error);
    assert_eq!((left(&e).len(), records(&e)), (0, 0));
}

/// What a crash left goes at the next start. A file of a person in the folder stays, and so does another folder.
#[test]
fn the_next_start_after_a_crash() {
    let mut e = Env::new("free-crash");
    fs::create_dir_all(e.path("v")).unwrap();
    fs::create_dir_all(e.path("jobs")).unwrap();
    let v = fs::canonicalize(e.path("v")).unwrap();
    let serial = sys::volume(&v).unwrap().serial;
    let jobs = e.path("jobs");
    let make = |id: &str, folder: &str, serial: u64| {
        let f = v.join(folder);
        fs::create_dir_all(&f).unwrap();
        for n in ["fill-00000000.tmp", "fill-last.tmp", "small-00000001.tmp", "spare.tmp", "conqueror-wipe.txt"] {
            fs::write(f.join(n), b"x").unwrap();
        }
        fs::write(jobs.join(format!("wipe-{id}.json")), json!({"v": 1, "folder": f.to_string_lossy(), "serial": serial}).to_string()).unwrap();
        f
    };
    let gone = make("0000000a", "Conqueror wipe of free space 0000000a", serial);
    let mine = make("0000000b", "Conqueror wipe of free space 0000000b", serial);
    fs::write(mine.join("mine.tmp"), b"stay").unwrap();
    let away = make("0000000c", "Conqueror wipe of free space 0000000c", serial ^ 1);
    // a record that names another folder
    let other = make("0000000d", "my files", serial);
    e.again(Hooks::default());
    e.call("copy_jobs", json!({}));
    assert!(!gone.exists() && away.join("fill-last.tmp").exists() && other.join("fill-last.tmp").exists());
    assert_eq!(fs::read(mine.join("mine.tmp")).unwrap(), b"stay");
    assert!(!mine.join("fill-last.tmp").exists());
    assert_eq!(records(&e), 2, "the record of the drive that is away, and the one of the folder that stays");
}
