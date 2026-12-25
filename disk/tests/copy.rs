//! The modes, the conflict rules and the filters of the safe copy.
mod copy_common;
use copy_common::*;
use serde_json::json;
use std::fs;

#[test]
fn a_tree_is_copied_and_checked() {
    let env = Env::new("tree");
    env.write("src/a.bin", &data(1, 3_000_000));
    env.write("src/sub/deep/b.txt", b"hello");
    env.write("src/empty.txt", b"");
    fs::create_dir_all(env.path("src/nothing")).unwrap();
    set_time(&env.path("src/a.bin"), 1_600_000_000);
    let plan = env.plan(&["src"], &["out/new"], json!({}));
    assert_eq!(plan.done["files"], 3, "{:?}", plan.events);
    assert_eq!(plan.done["folders"], 4);
    assert_eq!(plan.done["errors"], 0);
    let done = env.run(plan.done["job"].as_str().unwrap());
    assert_eq!(done.done["checked"], 3, "{:?}", done.events);
    assert_eq!(done.done["failed"], 0);
    assert_eq!(env.read("out/new/src/a.bin"), data(1, 3_000_000));
    assert_eq!(env.read("out/new/src/sub/deep/b.txt"), b"hello");
    assert_eq!(env.read("out/new/src/empty.txt"), b"");
    assert!(env.path("out/new/src/nothing").is_dir());
    let time = |p: &str| fs::metadata(env.path(p)).unwrap().modified().unwrap();
    assert_eq!(time("src/a.bin"), time("out/new/src/a.bin"));
    assert_eq!(time("src/sub"), time("out/new/src/sub"));
    assert!(env.parts().is_empty());
    let job = plan.done["job"].as_str().unwrap();
    assert!(env.items(job, "all").iter().filter(|i| i["kind"] == "file").all(|i| i["state"] == "checked" && i["hash"].as_str().unwrap().len() == 64));
    let jobs = env.call("copy_jobs", json!({}));
    assert_eq!(jobs.rows()[0]["state"], "done");
    assert_eq!(jobs.rows()[0]["done_files"], 3);
}

#[test]
fn the_check_decides_the_state() {
    let env = Env::new("states");
    env.write("s/a", b"abc");
    for (check, state) in [("none", "copied"), ("write", "copied"), ("read_back", "checked")] {
        let target = format!("t-{check}");
        let job = env.planned(&["s"], &[target.as_str()], json!({"check": check}));
        env.run(&job);
        assert_eq!(env.items(&job, "all")[1]["state"], state, "{check}");
    }
}

fn pair(name: &str) -> Env {
    let env = Env::new(name);
    env.write("s/new.txt", b"new");
    env.write("s/same.txt", b"same");
    env.write("s/older.txt", b"source is older");
    env.write("s/newer.txt", b"source is newer");
    env.write("t/s/same.txt", b"same");
    env.write("t/s/older.txt", b"target");
    env.write("t/s/newer.txt", b"target");
    for p in ["s/same.txt", "t/s/same.txt"] {
        set_time(&env.path(p), 1_500_000_000);
    }
    set_time(&env.path("s/older.txt"), 1_400_000_000);
    set_time(&env.path("t/s/older.txt"), 1_500_000_000);
    set_time(&env.path("s/newer.txt"), 1_600_000_000);
    set_time(&env.path("t/s/newer.txt"), 1_500_000_000);
    env
}

#[test]
fn conflict_skip() {
    let env = pair("skip");
    let plan = env.plan(&["s"], &["t"], json!({}));
    assert_eq!((plan.done["same"].as_u64(), plan.done["conflicts"].as_u64()), (Some(1), Some(2)), "{:?}", plan.events);
    let done = env.run(plan.done["job"].as_str().unwrap());
    assert_eq!(done.done["copied"], 1);
    assert_eq!(done.done["skipped"], 3);
    assert_eq!(env.read("t/s/older.txt"), b"target");
    assert_eq!(env.read("t/s/newer.txt"), b"target");
}

#[test]
fn conflict_replace_newer_different() {
    for (rule, older, newer) in [("replace", true, true), ("newer", false, true), ("different", true, true)] {
        let env = pair(rule);
        let done = env.copy(&["s"], &["t"], json!({"conflict": rule}));
        assert_eq!(done.done["failed"], 0, "{:?}", done.events);
        assert_eq!(env.read("t/s/older.txt") != b"target", older, "{rule}");
        assert_eq!(env.read("t/s/newer.txt") != b"target", newer, "{rule}");
        assert!(env.parts().is_empty());
    }
}

#[test]
fn conflict_keep_both_and_a_second_run_makes_no_third_file() {
    let env = pair("both");
    env.copy(&["s"], &["t"], json!({"conflict": "keep_both"}));
    assert_eq!(env.read("t/s/older.txt"), b"target");
    assert_eq!(env.read("t/s/older (2).txt"), b"source is older");
    assert!(!env.exists("t/s/same (2).txt"));
    let again = env.plan(&["s"], &["t"], json!({"conflict": "keep_both"}));
    assert_eq!(again.done["same"], 4, "{:?}", again.events);
    env.run(again.done["job"].as_str().unwrap());
    assert!(!env.exists("t/s/older (3).txt"));
}

#[test]
fn a_folder_and_a_file_with_one_name() {
    let env = Env::new("kinds");
    env.write("s/x/inner", b"1");
    env.write("s/y", b"2");
    env.write("t/s/x", b"a file");
    fs::create_dir_all(env.path("t/s/y")).unwrap();
    env.copy(&["s"], &["t"], json!({"conflict": "replace"}));
    assert_eq!(env.read("t/s/x"), b"a file");
    assert!(env.path("t/s/y").is_dir());
    env.copy(&["s"], &["t"], json!({"conflict": "keep_both"}));
    assert_eq!(env.read("t/s/x (2)/inner"), b"1");
    assert_eq!(env.read("t/s/y (2)"), b"2");
}

#[test]
fn a_target_that_changed_after_the_plan_stays() {
    let env = Env::new("late");
    env.write("s/a", b"source");
    env.write("s/b", b"source");
    env.write("t/s/a", b"old");
    let job = env.planned(&["s"], &["t"], json!({"conflict": "replace"}));
    env.write("t/s/a", b"changed by a person");
    env.write("t/s/b", b"came later");
    let done = env.run(&job);
    assert_eq!(done.done["failed"], 2, "{:?}", done.events);
    assert_eq!(done.codes(), ["changed", "changed"]);
    assert_eq!(env.read("t/s/a"), b"changed by a person");
    assert_eq!(env.read("t/s/b"), b"came later");
    assert!(env.parts().is_empty());
}

#[test]
fn a_move_removes_only_what_is_checked() {
    let env = Env::new("move");
    env.write("s/a", b"a");
    env.write("s/sub/b", b"b");
    env.write("s/keep", b"other");
    env.write("t/s/keep", b"target");
    let done = env.copy(&["s"], &["t"], json!({"mode": "move"}));
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    assert!(!env.exists("s/a") && !env.exists("s/sub"));
    assert_eq!(env.read("s/keep"), b"other");
    assert_eq!(env.read("t/s/keep"), b"target");
    assert_eq!(env.read("t/s/sub/b"), b"b");
}

/// Two targets: no rename, so the copies are checked before the removal.
#[test]
fn a_move_to_two_targets() {
    let env = Env::new("move2");
    env.write("s/a", &data(2, 100_000));
    env.write("s/sub/b", b"b");
    let done = env.copy(&["s"], &["t1", "t2"], json!({"mode": "move"}));
    assert_eq!(done.done["checked"], 2, "{:?}", done.events);
    assert!(!env.exists("s"));
    assert_eq!(env.read("t1/s/a"), data(2, 100_000));
    assert_eq!(env.read("t2/s/sub/b"), b"b");
    assert!(env.parts().is_empty());
}

#[test]
fn changes_and_mirror() {
    let env = pair("mirror");
    env.write("t/s/gone.txt", b"only here");
    env.write("t/s/old/deep.txt", b"only here too");
    env.write("t/s/cache/x", b"left alone");
    env.write("t/other.txt", b"not below the source");
    let plan = env.plan(&["s"], &["t"], json!({"mode": "mirror", "exclude": ["cache/"]}));
    assert_eq!(plan.done["deletes"], 2, "{:?}", plan.events);
    let job = plan.done["job"].as_str().unwrap();
    let done = env.run(job);
    assert_eq!(plan.done["delete_folders"], 1);
    assert_eq!(done.done["deletes"], 3);
    // nothing is deleted: Conqueror does that
    assert!(env.exists("t/s/gone.txt") && env.exists("t/s/old/deep.txt"));
    assert_eq!(env.read("t/s/older.txt"), b"source is older");
    let list = env.items(job, "delete");
    let paths: Vec<&str> = list.iter().map(|i| i["path"].as_str().unwrap()).collect();
    assert_eq!(paths, ["s/gone.txt", "s/old/deep.txt", "s/old"]);
    assert_eq!(env.items(job, "remove").len(), 3);
    let n = list[0]["n"].as_u64().unwrap();
    assert_eq!(env.call("copy_deleted", json!({"job": job, "items": [{"n": n, "ok": true, "text": ""}]})).done["count"], 1);
    assert_eq!(env.items(job, "delete")[0]["state"], "deleted");
}

#[test]
fn a_mirror_with_a_missing_source_lists_nothing() {
    let env = Env::new("mirror-missing");
    env.write("a/p/one", b"1");
    env.write("t/p/two", b"2");
    let plan = env.plan(&["a/p", "b/p"], &["t"], json!({"mode": "mirror"}));
    assert_eq!(plan.done["deletes"], 0, "{:?}", plan.events);
    assert_eq!(plan.done["errors"], 1);
}

#[test]
fn filters() {
    let env = Env::new("filters");
    env.write("s/a.JPG", b"12345");
    env.write("s/a.txt", b"12345");
    env.write("s/big.jpg", &[0; 100]);
    env.write("s/cache/c.jpg", b"1");
    env.write("s/docs/d.txt", b"1");
    env.write("s/keep/sub/e.jpg", b"1");
    let done = env.copy(&["s"], &["t"], json!({"include": ["*.jpg"], "exclude": ["Cache/"], "max_size": 50}));
    assert_eq!(done.done["copied"], 2, "{:?}", done.events);
    assert!(env.exists("t/s/a.JPG") && env.exists("t/s/keep/sub/e.jpg"));
    assert!(!env.exists("t/s/a.txt") && !env.exists("t/s/cache") && !env.exists("t/s/docs"));
    env.copy(&["s"], &["u"], json!({"exclude": ["keep/*", "*.txt"]}));
    assert!(env.exists("u/s/cache/c.jpg") && !env.exists("u/s/keep/sub") && !env.exists("u/s/a.txt"));
}

#[test]
fn two_sources_never_write_one_name() {
    let env = Env::new("twice");
    env.write("a/p/f.txt", b"first");
    env.write("b/p/F.TXT", b"second!");
    env.write("b/p/f.txt.bak", b"x");
    let done = env.copy(&["a/p", "b/p"], &["t"], json!({}));
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    let mut all: Vec<Vec<u8>> = fs::read_dir(env.path("t/p")).unwrap().map(|e| fs::read(e.unwrap().path()).unwrap()).collect();
    all.sort();
    assert_eq!(all, [b"first".to_vec(), b"second!".to_vec(), b"x".to_vec()]);
}

#[test]
fn overlaps_are_errors_of_the_plan() {
    let env = Env::new("overlap");
    env.write("s/sub/a", b"1");
    env.write("u/s/x", b"1");
    let refused = |sources: &[&str], targets: &[&str], more| {
        let a = env.plan(sources, targets, more);
        assert!(a.done["job"].is_null() && a.done["errors"].as_u64() >= Some(1), "{sources:?} {targets:?} {:?}", a.events);
    };
    refused(&["s"], &["s"], json!({}));
    refused(&["s"], &["s/sub"], json!({}));
    refused(&["s"], &["s/sub/new"], json!({}));
    refused(&["s"], &["."], json!({}));
    refused(&["s/sub/a"], &["s/sub"], json!({}));
    refused(&["s", "s/sub"], &["t"], json!({}));
    refused(&["s", "s"], &["t"], json!({}));
    refused(&["s"], &["t", "t"], json!({}));
    refused(&["s"], &["t", "t/inner"], json!({}));
    refused(&["missing"], &["t"], json!({}));
    assert_eq!(fs::read_dir(env.path("jobs")).unwrap().count(), 1, "only the lock");
    // a copy of a file beside itself, with "keep both"
    env.copy(&["s/sub/a"], &["s/sub"], json!({"conflict": "keep_both"}));
    assert_eq!(env.read("s/sub/a (2)"), b"1");
}

#[test]
fn a_full_disk_and_fat32_stop_the_plan_or_the_file() {
    use conqueror_disk::copy::Hooks;
    use std::sync::Arc;
    let env = Env::with("fat", Hooks { volume: Some(Arc::new(|p, v| if p.ends_with("full") { v.free = 10 } else if p.ends_with("fat") { v.most = 10 })), ..Default::default() });
    env.write("s/small", b"1");
    env.write("s/large", &[1; 100]);
    let a = env.plan(&["s"], &["t", "full"], json!({}));
    assert!(a.done["job"].is_null() && a.codes().contains(&"space".into()), "{:?}", a.events);
    let a = env.plan(&["s"], &["fat"], json!({"mode": "move"}));
    assert_eq!(a.done["errors"], 1);
    let done = env.run(a.done["job"].as_str().unwrap());
    assert_eq!(done.done["failed"], 1, "{:?}", done.events);
    assert!(done.codes().contains(&"too_large".into()));
    assert_eq!(env.read("s/large"), [1; 100]);
}

#[test]
fn bad_requests() {
    let env = Env::new("bad");
    env.write("s/a", b"1");
    let t = env.text("t");
    let s = env.text("s");
    for args in [json!({"sources": [s], "targets": []}), json!({"sources": ["relative"], "targets": [t]}), json!({"sources": [s], "targets": ["x/y"]}),
        json!({"sources": [s], "targets": [t], "mode": "erase"}), json!({"sources": [s], "targets": [t], "more": 1})] {
        assert_eq!(env.call("copy_plan", args.clone()).error.as_deref(), Some("protocol"), "{args}");
    }
    for job in ["../../x", "0123456789abcdeg", "0123456789abcdef"] {
        assert!(env.run(job).error.is_some());
    }
}

/// A file that a program holds is counted on its own.
#[test]
fn a_file_in_use_is_counted() {
    use conqueror_disk::copy::Hooks;
    use std::sync::Arc;
    let busy = || std::io::Error::from_raw_os_error(if cfg!(windows) { 32 } else { 16 });
    let env = Env::with("inuse", Hooks { read: Some(Arc::new(move |p, _, _| p.ends_with("held").then(busy))), ..Default::default() });
    env.write("s/held", b"1");
    env.write("s/free", b"2");
    let done = env.copy(&["s"], &["t"], json!({}));
    assert_eq!((done.done["failed"].as_u64(), done.done["in_use"].as_u64()), (Some(1), Some(1)), "{:?}", done.events);
    let jobs = env.call("copy_jobs", json!({}));
    assert_eq!((&jobs.rows()[0]["failed"], &jobs.rows()[0]["in_use"]), (&json!(1), &json!(1)));
    assert!(env.parts().is_empty() && !env.exists("t/s/held"));
}
