//! Hash files, reports, the queue, pause and limit, camera cards, and what a file has beside its bytes.
mod copy_common;
use copy_common::*;
use conqueror_disk::copy::Hooks;
use serde_json::{json, Value};
use std::fs;
use std::sync::atomic::Ordering;
use std::sync::Arc;
use std::time::{Duration, Instant};

#[test]
fn hash_files_and_their_check() {
    let env = Env::new("hashes");
    env.write("s/a", b"abc");
    env.write("s/sub/b c.txt", &data(1, 2_000_000));
    env.write("t/s/same", b"same");
    env.write("s/same", b"same");
    let time = fs::metadata(env.path("t/s/same")).unwrap().modified().unwrap();
    fs::OpenOptions::new().write(true).open(env.path("s/same")).unwrap().set_times(fs::FileTimes::new().set_modified(time)).unwrap();
    env.copy(&["s"], &["t"], json!({"title": "Trip: 1", "hash_file": true}));
    let text = String::from_utf8(env.read("t/Trip_ 1.sha256")).unwrap();
    assert!(text.contains("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *s/a\n"), "{text}");
    assert!(text.contains(" *s/same\n") && text.contains(" *s/sub/b c.txt\n"));
    let check = env.call("hash_check", json!({"file": env.text("t/Trip_ 1.sha256")}));
    assert_eq!((check.done["same"].as_u64(), check.done["new"].as_u64()), (Some(3), Some(0)), "{:?}", check.events);
    // the same list is not written again, and another list does not replace the file
    env.copy(&["s"], &["t"], json!({"title": "Trip: 1", "hash_file": true}));
    assert!(!env.exists("t/Trip_ 1 (2).sha256"));
    env.copy(&["s/a"], &["t"], json!({"title": "Trip: 1", "hash_file": true}));
    assert!(env.exists("t/Trip_ 1 (2).sha256"));

    env.write("t/s/a", b"abd");
    fs::remove_file(env.path("t/s/same")).unwrap();
    env.write("t/s/extra", b"1");
    let check = env.call("hash_check", json!({"file": env.text("t/Trip_ 1.sha256")}));
    let d = &check.done;
    assert_eq!((d["different"].as_u64(), d["missing"].as_u64(), d["new"].as_u64()), (Some(1), Some(1), Some(3)), "{:?}", check.events);
}

#[test]
fn each_algorithm_and_each_form() {
    let env = Env::new("forms");
    env.write("f/abc", b"abc");
    env.write("outside", b"abc");
    for (algorithm, hash) in [("sha256", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), ("sha1", "a9993e364706816aba3e25717850c26c9cd0d89d"),
        ("md5", "900150983cd24fb0d6963f7d28e17f72"), ("xxh64", "44bc2cf5ad770999")] {
        let file = format!("{algorithm}.sums");
        let made = env.call("hash_make", json!({"folder": env.text("f"), "file": env.text(&file), "algorithm": algorithm}));
        assert_eq!(made.done["files"], 1, "{:?} {:?}", made.error, made.events);
        assert_eq!(String::from_utf8(env.read(&file)).unwrap(), format!("{hash} *abc\n"));
        assert!(env.call("hash_make", json!({"folder": env.text("f"), "file": env.text(&file)})).error.is_some(), "never over a file");
    }
    let bsd = "; a comment\r\nSHA1 (abc) = A9993E364706816ABA3E25717850C26C9CD0D89D\r\n\r\n900150983cd24fb0d6963f7d28e17f72  ./abc\r\n\
        900150983cd24fb0d6963f7d28e17f72 *../outside\r\n";
    env.write("bsd.txt", bsd.as_bytes());
    let check = env.call("hash_check", json!({"file": env.text("bsd.txt"), "folder": env.text("f")}));
    assert_eq!((check.done["same"].as_u64(), check.done["failed"].as_u64()), (Some(2), Some(1)), "{:?}", check.events);
    env.write("no.txt", b"not a hash file\n");
    assert!(env.call("hash_check", json!({"file": env.text("no.txt")})).error.is_some());
}

#[test]
fn reports_escape_names() {
    let env = Env::new("report");
    env.write("s/=cmd & co.txt", b"1");
    let job = env.planned(&["s/=cmd & co.txt"], &["t"], json!({"title": "<b>"}));
    env.run(&job);
    for format in ["html", "csv", "text"] {
        let file = env.text(&format!("r.{format}"));
        let done = env.call("copy_report", json!({"job": job, "format": format, "file": file}));
        assert_eq!(done.done["file"], json!(file), "{:?}", done.events);
        assert!(env.call("copy_report", json!({"job": job, "format": format, "file": file})).error.is_some());
    }
    let html = String::from_utf8(env.read("r.html")).unwrap();
    assert!(html.contains("&lt;b&gt;") && html.contains("=cmd &amp; co.txt") && !html.contains("<b>"));
    // the cells are full paths here; a title is not a formula either
    assert!(String::from_utf8(env.read("r.csv")).unwrap().contains("\"checked\""));
}

#[test]
fn forget_removes_the_parts_and_no_other_file() {
    let env = Env::new("forget");
    env.write("s/a", b"1");
    env.write("t/s/other", b"2");
    let job = env.planned(&["s"], &["t"], json!({}));
    env.write(&format!("t/s/.cq-{job}-2.part"), b"half");
    let done = env.call("copy_forget", json!({"job": job}));
    assert_eq!(done.done["parts"], 1, "{:?} {:?}", done.error, done.events);
    assert!(env.parts().is_empty() && env.exists("t/s/other") && !env.exists(&format!("jobs/{job}")));
}

#[test]
fn a_second_process_is_busy() {
    let env = Env::new("lock");
    env.call("copy_jobs", json!({}));
    let other = conqueror_disk::copy::Copier::new(&env.dir.join("jobs"), Hooks::default());
    let (job, _) = env.job(json!({}));
    assert_eq!((other.operation("copy_jobs").unwrap())(&job).unwrap_err().code, "busy");
    assert!(env.copier.operation("facts").is_none());
}

fn wait_for(what: impl Fn() -> bool) {
    let start = Instant::now();
    while !what() {
        assert!(start.elapsed() < Duration::from_secs(8), "it did not come");
        std::thread::sleep(Duration::from_millis(5));
    }
}

fn state(env: &Env, job: &str) -> String {
    let jobs = env.call("copy_jobs", json!({}));
    jobs.rows().iter().find(|r| r["job"] == job).unwrap()["state"].as_str().unwrap().to_string()
}

#[test]
fn pause_resume_and_the_queue() {
    let env = Env::with("queue", Hooks { block: 4096, ..Default::default() });
    env.write("s/a", &data(1, 100_000));
    env.write("s/b", b"b");
    env.write("s/c", b"c");
    let first = env.planned(&["s/a"], &["t1"], json!({}));
    let second = env.planned(&["s/b"], &["t2"], json!({}));
    let third = env.planned(&["s/c"], &["t3"], json!({}));
    let jobs: Vec<_> = [&first, &second, &third].iter().map(|j| env.job(json!({"job": j}))).collect();
    jobs[0].0.control.paused.store(true, Ordering::Relaxed);
    std::thread::scope(|s| {
        let run = |k: usize| {
            let (env, jobs) = (&env, &jobs);
            s.spawn(move || env.run_job("copy_run", &jobs[k].0, &jobs[k].1))
        };
        let a = run(0);
        wait_for(|| state(&env, &first) == "paused");
        assert_eq!(env.run(&first).error.as_deref(), Some("busy"));
        assert_eq!(env.call("copy_forget", json!({"job": first})).error.as_deref(), Some("busy"));
        // the same disk: they wait
        let b = run(1);
        wait_for(|| state(&env, &second) == "waiting");
        let c = run(2);
        wait_for(|| state(&env, &third) == "waiting");
        assert!(!env.exists("t2/b") && !env.exists("t1/a"));
        jobs[2].0.control.first.store(true, Ordering::Relaxed);
        std::thread::sleep(Duration::from_millis(100));
        jobs[0].0.control.paused.store(false, Ordering::Relaxed);
        for t in [a, b, c] {
            assert_eq!(t.join().unwrap().done["checked"], 1);
        }
    });
    let time = |p: &str| fs::metadata(env.path(p)).unwrap();
    assert_eq!(env.read("t1/a"), data(1, 100_000));
    assert!(time("t2/b").len() == 1 && time("t3/c").len() == 1);
    let phases = |k: usize| jobs[k].1.events().iter().filter_map(|e| e["phase"].as_str().map(str::to_string)).collect::<Vec<_>>();
    assert!(phases(0).contains(&"paused".into()) && phases(1).contains(&"waiting".into()));
}

#[test]
fn a_stop_while_it_waits() {
    let env = Env::new("waitstop");
    env.write("s/a", b"a");
    let job = env.planned(&["s/a"], &["t"], json!({}));
    let (run, sink) = env.job(json!({"job": job}));
    run.control.paused.store(true, Ordering::Relaxed);
    std::thread::scope(|s| {
        let t = s.spawn(|| env.run_job("copy_run", &run, &sink));
        wait_for(|| state(&env, &job) == "paused");
        run.stop.store(true, Ordering::Relaxed);
        assert_eq!(t.join().unwrap().error.as_deref(), Some("stopped"));
    });
    assert_eq!(state(&env, &job), "stopped");
    assert!(!env.exists("t/a"));
}

#[test]
fn the_limit_slows_the_read() {
    let env = Env::with("limit", Hooks { block: 16384, ..Default::default() });
    env.write("s/a", &data(2, 400_000));
    let job = env.planned(&["s/a"], &["t"], json!({}));
    let start = Instant::now();
    let done = env.call("copy_run", json!({"job": job, "limit": 800_000}));
    let took = start.elapsed();
    assert_eq!(done.done["checked"], 1);
    assert!(took > Duration::from_millis(300) && took < Duration::from_secs(5), "{took:?}");
    // at most five events of progress in one second, and one at the start and at the end
    let count = done.events.iter().filter(|e| e["event"] == "progress").count() as u128;
    assert!(count <= took.as_millis() / 200 + 4, "{count} in {took:?}");
}

/// A TIFF block with the make, the model and the date.
fn exif(model: &str, date: &str) -> Vec<u8> {
    let mut t = b"II*\0\x08\0\0\0".to_vec();
    let entry = |t: &mut Vec<u8>, tag: u16, kind: u16, count: u32, value: u32| {
        t.extend(tag.to_le_bytes());
        t.extend(kind.to_le_bytes());
        t.extend(count.to_le_bytes());
        t.extend(value.to_le_bytes());
    };
    let strings = 8 + 2 + 2 * 12 + 4;
    let folder = strings + model.len() as u32 + 1;
    t.extend(2u16.to_le_bytes());
    entry(&mut t, 0x0110, 2, model.len() as u32 + 1, strings);
    entry(&mut t, 0x8769, 4, 1, folder);
    t.extend(0u32.to_le_bytes());
    t.extend(model.as_bytes());
    t.push(0);
    t.extend(1u16.to_le_bytes());
    entry(&mut t, 0x9003, 2, 20, folder + 2 + 12 + 4);
    t.extend(0u32.to_le_bytes());
    t.extend(date.as_bytes());
    t.push(0);
    t
}
fn jpeg(model: &str, date: &str, tail: &str) -> Vec<u8> {
    let block = exif(model, date);
    let mut j = vec![0xFF, 0xD8, 0xFF, 0xE1];
    j.extend((block.len() as u16 + 8).to_be_bytes());
    j.extend(b"Exif\0\0");
    j.extend(block);
    j.extend([0xFF, 0xDA]);
    j.extend(tail.as_bytes());
    j
}
fn mp4(secs_1970: u64) -> Vec<u8> {
    let boxed = |kind: &[u8], body: Vec<u8>| [&(body.len() as u32 + 8).to_be_bytes()[..], kind, &body].concat();
    let mut mvhd = vec![0u8; 4];
    mvhd.extend((secs_1970 as u32 + 2_082_844_800).to_be_bytes());
    mvhd.extend([0; 92]);
    [boxed(b"ftyp", b"isom\0\0\0\0".to_vec()), boxed(b"moov", boxed(b"mvhd", mvhd))].concat()
}

#[test]
fn a_camera_card_goes_into_folders_of_dates() {
    let env = Env::new("card");
    env.write("card/DCIM/100/A.JPG", &jpeg("Cam: One", "2024:03:05 10:00:00", "first"));
    env.write("card/DCIM/101/A.JPG", &jpeg("Cam: One", "2024:03:05 11:00:00", "other"));
    env.write("card/DCIM/102/A.JPG", &jpeg("Cam: One", "2024:03:05 10:00:00", "first"));
    let t = fs::metadata(env.path("card/DCIM/100/A.JPG")).unwrap().modified().unwrap();
    fs::OpenOptions::new().write(true).open(env.path("card/DCIM/102/A.JPG")).unwrap().set_times(fs::FileTimes::new().set_modified(t)).unwrap();
    // noon, so each time zone gives the same day
    env.write("card/DCIM/100/V.MP4", &mp4(1_700_000_000 - 1_700_000_000 % 86400 + 43200));
    env.write("card/notes.txt", b"n");
    set_time(&env.path("card/notes.txt"), 1_600_000_000 - 1_600_000_000 % 86400 + 43200);
    let done = env.copy(&["card"], &["t"], json!({"mode": "card", "card_folders": "{yyyy}/{mm}-{dd} {camera}"}));
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    assert_eq!(done.done["skipped"], 1, "the same file a second time");
    assert!(env.read("t/2024/03-05 Cam_ One/A.JPG").ends_with(b"first"));
    assert!(env.read("t/2024/03-05 Cam_ One/A (2).JPG").ends_with(b"other"));
    assert!(env.exists("t/2023/11-14 Camera/V.MP4"));
    assert!(env.exists("t/2020/09-13 Camera/notes.txt"));
    assert!(!env.exists("t/DCIM") && !env.exists("t/card"));
    assert!(env.plan(&["card"], &["u"], json!({"mode": "card", "card_folders": "../{yyyy}"})).error.is_some());
}

/// Bytes that a camera never wrote: no crash, no long loop.
#[test]
fn hostile_pictures() {
    let env = Env::new("hostile");
    let good = [jpeg("M", "2024:01:01 00:00:00", ""), exif("M", "2024:01:01 00:00:00"), mp4(1_700_000_000)];
    let mut k = 0;
    for base in &good {
        for round in 0..150u64 {
            let mut b = base.clone();
            for (i, v) in data(round, 6).chunks(2).enumerate() {
                let at = (usize::from(v[0]) * 7 + i * 13) % b.len();
                b[at] = v[1] | if round % 3 == 0 { 0xF0 } else { 0 };
            }
            if round % 5 == 0 {
                b.truncate(usize::from(data(round, 1)[0]) % b.len());
            }
            env.write(&format!("card/{k}"), &b);
            k += 1;
        }
    }
    let plan = env.plan(&["card"], &["t"], json!({"mode": "card"}));
    assert_eq!(plan.done["files"], 450, "{:?}", plan.error);
}

#[test]
fn hard_links_stay_hard_links() {
    for mode in ["copy", "move"] {
        let env = Env::new("links");
        env.write("s/a", b"one file");
        fs::hard_link(env.path("s/a"), env.path("s/b")).unwrap();
        let done = env.copy(&["s"], &["t", "u"], json!({"mode": mode}));
        assert_eq!(done.done["checked"], 2, "{:?}", done.events);
        for t in ["t", "u"] {
            env.write(&format!("{t}/s/a"), b"changed");
            assert_eq!(env.read(&format!("{t}/s/b")), b"changed", "{mode}");
        }
        assert_eq!(env.exists("s/a"), mode == "copy");
    }
}

#[test]
fn long_names_and_unicode() {
    let env = Env::new("long");
    let deep = format!("s/{}/{}/{}/Ω 漢字 é.txt", "a".repeat(100), "b".repeat(100), "c".repeat(100));
    let full = if cfg!(windows) { std::path::PathBuf::from(format!("\\\\?\\{}", env.text(&deep))) } else { env.path(&deep) };
    fs::create_dir_all(full.parent().unwrap()).unwrap();
    fs::write(&full, b"deep").unwrap();
    let done = env.copy(&["s"], &["t"], json!({"mode": "move"}));
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    let moved = full.to_str().unwrap().replace(&env.text("s"), &env.text("t/s"));
    assert_eq!(fs::read(&moved).unwrap(), b"deep");
    assert!(!env.exists("s"));
    let _ = fs::remove_dir_all(if cfg!(windows) { format!("\\\\?\\{}", env.text("t")) } else { env.text("t") });
}

#[cfg(windows)]
#[test]
fn names_that_end_with_a_dot_or_a_space() {
    let env = Env::new("dots");
    fs::create_dir_all(env.path("s")).unwrap();
    let verbatim = |rel: &str| format!("\\\\?\\{}", env.text(rel));
    for name in ["s/dot.", "s/space ", "s/nul"] {
        fs::write(verbatim(name), name).unwrap();
    }
    env.write("s/dot", b"other file");
    let done = env.copy(&["s"], &["t"], json!({}));
    assert_eq!(done.done["checked"], 4, "{:?}", done.events);
    for name in ["dot.", "space ", "nul"] {
        assert_eq!(fs::read(verbatim(&format!("t/s/{name}"))).unwrap(), format!("s/{name}").as_bytes());
    }
    assert_eq!(env.read("t/s/dot"), b"other file");
    // FAT can't hold such a name
    let fat = Env::with("fatdots", Hooks { volume: Some(Arc::new(|_, v| v.plain_names = true)), ..Default::default() });
    fs::create_dir_all(fat.path("s")).unwrap();
    fs::write(format!("\\\\?\\{}", fat.text("s/dot.")), b"1").unwrap();
    let plan = fat.plan(&["s"], &["t"], json!({}));
    assert!(plan.codes().contains(&"name".into()) && plan.done["errors"] == 1, "{:?}", plan.events);
    for e in [&env, &fat] {
        fs::remove_dir_all(verbatim_of(e)).unwrap();
    }
}
#[cfg(windows)]
fn verbatim_of(e: &Env) -> String {
    format!("\\\\?\\{}", e.text("s"))
}

#[cfg(windows)]
#[test]
fn streams_attributes_and_times() {
    use std::os::windows::fs::MetadataExt;
    let env = Env::new("streams");
    env.write("s/f/a", b"main");
    fs::write(format!("{}:extra", env.text("s/f/a")), data(1, 200_000)).unwrap();
    fs::write(format!("{}:note", env.text("s/f")), b"on the folder").unwrap();
    let mut p = fs::metadata(env.path("s/f/a")).unwrap().permissions();
    p.set_readonly(true);
    fs::set_permissions(env.path("s/f/a"), p).unwrap();
    let done = env.copy(&["s"], &["t"], json!({"permissions": true}));
    assert_eq!(done.done["checked"], 1, "{:?}", done.events);
    assert_eq!(fs::read(format!("{}:extra", env.text("t/s/f/a"))).unwrap(), data(1, 200_000));
    assert_eq!(fs::read(format!("{}:note", env.text("t/s/f"))).unwrap(), b"on the folder");
    let meta = |p: &str| fs::metadata(env.path(p)).unwrap();
    for (a, b) in [("s/f/a", "t/s/f/a"), ("s/f", "t/s/f")] {
        assert_eq!(meta(a).creation_time(), meta(b).creation_time(), "{a}");
        assert_eq!(meta(a).last_write_time(), meta(b).last_write_time(), "{a}");
    }
    assert!(meta("t/s/f/a").permissions().readonly());
    // a move of a read-only file to two targets
    let done = env.copy(&["s"], &["u", "v"], json!({"mode": "move"}));
    assert_eq!(done.done["checked"], 1, "{:?}", done.events);
    assert!(!env.exists("s"));
    // a target without streams: a warning, and the move keeps the source
    let fat = Env::with("nostreams", Hooks { volume: Some(Arc::new(|_, v| v.streams = false)), ..Default::default() });
    fat.write("s/a", b"1");
    fs::write(format!("{}:extra", fat.text("s/a")), b"2").unwrap();
    fat.write("s/mark", b"3");
    fs::write(format!("{}:Zone.Identifier", fat.text("s/mark")), b"4").unwrap();
    let plan = fat.plan(&["s"], &["t", "u"], json!({"mode": "move"}));
    assert_eq!(plan.codes(), ["streams", "streams"], "{:?}", plan.events);
    let job = plan.done["job"].as_str().unwrap().to_string();
    fat.run(&job);
    assert!(fat.exists("s/a") && !fat.exists("s/mark"));
    let report = fat.text("r.txt");
    fat.call("copy_report", json!({"job": job, "format": "text", "file": report}));
    assert!(String::from_utf8(fat.read("r.txt")).unwrap().contains("can't keep the extra data"));
}

#[cfg(windows)]
#[test]
fn a_sparse_file_stays_sparse() {
    use std::os::windows::fs::MetadataExt;
    let env = Env::new("sparse");
    let p = env.write("s/a", b"start");
    let ok = std::process::Command::new("fsutil").args(["sparse", "setflag"]).arg(&p).status().unwrap().success();
    assert!(ok);
    fs::OpenOptions::new().write(true).open(&p).unwrap().set_len(5_000_000).unwrap();
    let done = env.copy(&["s"], &["t"], json!({}));
    assert_eq!(done.done["checked"], 1, "{:?}", done.events);
    assert!(fs::metadata(env.path("t/s/a")).unwrap().file_attributes() & 0x200 != 0);
    assert_eq!(env.read("t/s/a"), env.read("s/a"));
}

#[cfg(unix)]
#[test]
fn a_mode_a_link_an_attribute_and_a_hole() {
    use std::os::unix::fs::{MetadataExt, PermissionsExt};
    let env = Env::new("unix");
    let p = env.write("s/a", b"start");
    fs::OpenOptions::new().write(true).open(&p).unwrap().set_len(5_000_000).unwrap();
    fs::set_permissions(&p, fs::Permissions::from_mode(0o4751)).unwrap();
    env.write("s/ro", b"1");
    fs::set_permissions(env.path("s/ro"), fs::Permissions::from_mode(0o400)).unwrap();
    std::os::unix::fs::symlink("nowhere", env.path("s/broken")).unwrap();
    let name = std::ffi::CString::new("user.note").unwrap();
    let path = std::ffi::CString::new(p.to_str().unwrap()).unwrap();
    // tmpfs of an old kernel has no user attributes
    let attribute = unsafe { libc::setxattr(path.as_ptr(), name.as_ptr(), b"hi".as_ptr().cast(), 2, 0) } == 0;
    let done = env.copy(&["s"], &["t"], json!({}));
    assert_eq!(done.done["failed"], 0, "{:?}", done.events);
    let meta = fs::metadata(env.path("t/s/a")).unwrap();
    assert_eq!(meta.mode() & 0o7777, 0o751, "no setuid without permissions");
    assert!(meta.blocks() * 512 < 1_000_000);
    assert_eq!(meta.mtime_nsec(), fs::metadata(&p).unwrap().mtime_nsec());
    assert_eq!(fs::metadata(env.path("t/s/ro")).unwrap().mode() & 0o777, 0o400);
    assert_eq!(fs::read_link(env.path("t/s/broken")).unwrap().to_str(), Some("nowhere"));
    if attribute {
        let to = std::ffi::CString::new(env.text("t/s/a")).unwrap();
        let mut value = [0u8; 8];
        assert_eq!(unsafe { libc::getxattr(to.as_ptr(), name.as_ptr(), value.as_mut_ptr().cast(), 8) }, 2);
    }
    // a name that is not Unicode fails, and is not renamed
    use std::os::unix::ffi::OsStrExt;
    fs::write(env.path("s").join(std::ffi::OsStr::from_bytes(b"bad\xff")), b"1").unwrap();
    let plan = env.plan(&["s"], &["u"], json!({}));
    assert!(plan.codes().contains(&"name".into()) && plan.done["errors"] == 1, "{:?}", plan.events);
    env.run(plan.done["job"].as_str().unwrap());
    assert_eq!(fs::read_dir(env.path("u/s")).unwrap().count(), 3);
}

#[test]
fn a_shadow_copy_gives_the_bytes() {
    let env = Env::new("shadow");
    env.write("live/a", b"now");
    env.write("shadow/a", b"then");
    let job = env.planned(&["live/a"], &["t", "u"], json!({"mode": "move"}));
    let volume = format!("{}{}", env.text("live"), std::path::MAIN_SEPARATOR);
    let done = env.call("copy_run", json!({"job": job, "shadow": [{"volume": volume, "path": env.text("shadow")}]}));
    assert_eq!((done.done["checked"].as_u64(), done.done["failed"].as_u64()), (Some(1), Some(1)), "{:?}", done.events);
    assert_eq!(done.codes(), ["changed"]);
    assert_eq!(env.read("t/a"), b"then");
    assert_eq!(env.read("live/a"), b"now", "the file is not the one of the shadow copy, so it stays");
}

/// Another program holds the source so that nobody can rename it: the copy is good, and the move says that the source stays.
#[cfg(windows)]
#[test]
fn a_source_that_cannot_go_is_told() {
    use std::os::windows::fs::OpenOptionsExt;
    let env = Env::new("stays");
    env.write("s/a", b"held");
    let job = env.planned(&["s/a"], &["t", "u"], json!({"mode": "move"}));
    // shares reads and writes, not the removal
    let held = fs::OpenOptions::new().read(true).share_mode(3).open(env.path("s/a")).unwrap();
    let done = env.run(&job);
    assert_eq!((done.done["checked"].as_u64(), done.done["failed"].as_u64(), done.done["in_use"].as_u64()), (Some(1), Some(1), Some(1)), "{:?}", done.events);
    assert_eq!(env.read("s/a"), b"held");
    drop(held);
    assert_eq!(env.run(&job).done["failed"], 0);
    assert!(!env.exists("s/a"));
}

/// The loop of the program: a run that pauses and goes on by `read_say`.
#[test]
fn the_server_loop() {
    let env = Env::new("serve");
    env.write("s/a", b"a");
    let lines = [
        json!({"v": 1, "id": 1, "req": "read", "op": "copy_plan", "args": {"sources": [env.text("s")], "targets": [env.text("t")]}}),
        json!({"v": 1, "id": 2, "req": "read", "op": "smart"}),
        json!({"v": 1, "id": 3, "req": "read_say", "word": "dance"}),
    ];
    let input: String = lines.iter().map(|l| format!("{l}\n")).collect();
    let sink = Sink::default();
    let out: conqueror_disk::job::Out = Arc::new(std::sync::Mutex::new(Box::new(sink.clone())));
    conqueror_disk::copy::serve(std::io::Cursor::new(input), out.clone(), env.copier.clone());
    let events = sink.events();
    assert_eq!(events[0]["event"], "ready");
    let errors: Vec<&Value> = events.iter().filter(|e| e["event"] == "error").collect();
    assert_eq!(errors.len(), 2, "{events:?}");
    // the disk program refuses the operations of the copy and wrong words. A pause is for image_make, and without a read it does nothing
    let sink = Sink::default();
    let out: conqueror_disk::job::Out = Arc::new(std::sync::Mutex::new(Box::new(sink.clone())));
    let input = format!("{}\n{}\n{}\n", lines[0], json!({"v": 1, "id": 4, "req": "read_say", "word": "pause"}), json!({"v": 1, "id": 5, "req": "read_say", "word": "dance"}));
    conqueror_disk::serve::serve(std::io::Cursor::new(input), out, false);
    assert_eq!(sink.events().iter().filter(|e| e["code"] == "protocol").count(), 2, "{:?}", sink.events());
}

/// A name that looks like the BSD form of a hash line.
#[test]
fn a_hash_line_with_a_name_like_the_other_form() {
    let env = Env::new("bsdname");
    env.write("f/a (1) = b.txt", b"abc");
    env.call("hash_make", json!({"folder": env.text("f"), "file": env.text("f.sha256")}));
    let check = env.call("hash_check", json!({"file": env.text("f.sha256"), "folder": env.text("f")}));
    assert_eq!((&check.error, check.done["same"].as_u64()), (&None, Some(1)), "{:?}", check.events);
}

/// The German sharp s is not "ss" for a file system: each item keeps its name, and two folders stay two folders.
#[test]
fn names_with_a_sharp_s() {
    let env = Env::new("sharp");
    for (p, d) in [("s/Ma\u{df}e/a", "1"), ("s/Masse/b", "2"), ("s/stra\u{df}e", "3"), ("s/strasse", "4")] {
        env.write(p, d.as_bytes());
    }
    let r = env.copy(&["s"], &["t"], json!({"mode": "mirror"}));
    assert_eq!(r.done["failed"], 0, "{:?}", r.events);
    for (p, d) in [("t/s/Ma\u{df}e/a", "1"), ("t/s/Masse/b", "2"), ("t/s/stra\u{df}e", "3"), ("t/s/strasse", "4")] {
        assert!(env.exists(p), "{p}");
        assert_eq!(env.read(p), d.as_bytes(), "{p}");
    }
    assert!(!env.exists("t/s/Masse/a") && !env.exists("t/s/Ma\u{df}e/b"));
}

/// A letter with a large form of two characters: a file system without case has one name for both.
#[test]
fn greek_letters_with_an_iota() {
    use conqueror_disk::copy::util::folded_exact;
    for (a, b) in [("\u{1f80}", "\u{1f88}"), ("\u{1fa7}", "\u{1faf}"), ("\u{1fb3}", "\u{1fbc}"), ("\u{1ff3}", "\u{1ffc}")] {
        assert_eq!(folded_exact(a, true), folded_exact(b, true));
        assert_ne!(folded_exact(a, false), folded_exact(b, false));
    }
    assert_ne!(folded_exact("\u{df}", true), folded_exact("ss", true));
}

#[test]
fn a_time_at_the_start_of_1970_stays() {
    let env = Env::new("epoch");
    env.write("s/a", b"abc");
    fs::OpenOptions::new().write(true).open(env.path("s/a")).unwrap().set_times(fs::FileTimes::new().set_modified(std::time::UNIX_EPOCH)).unwrap();
    env.copy(&["s"], &["t"], json!({}));
    assert_eq!(fs::metadata(env.path("t/s/a")).unwrap().modified().unwrap(), std::time::UNIX_EPOCH);
}
