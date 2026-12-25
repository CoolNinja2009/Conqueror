use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use conqueror_disk::dev::{Dev, Faulty, MemDev};
use conqueror_disk::job::{Fail, Job, Out, PartRef};
use conqueror_disk::speed::{room, run_file, speed_dev, Histogram, RANDOM_WRITE_MOST};
use serde_json::{json, Value};

const MIB: u64 = 1024 * 1024;

#[derive(Clone, Default)]
struct Buffer(Arc<Mutex<Vec<u8>>>);
impl Write for Buffer {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
impl Buffer {
    fn events(&self) -> Vec<Value> {
        let text = String::from_utf8(self.0.lock().unwrap().clone()).unwrap();
        text.lines().map(|l| serde_json::from_str(l).unwrap()).collect()
    }
    fn rows(&self) -> Vec<Value> {
        self.events().into_iter().filter(|e| e["event"] == "row").collect()
    }
}

fn job(args: Value, part: Option<PartRef>) -> (Job, Buffer) {
    let buffer = Buffer::default();
    let out: Out = Arc::new(Mutex::new(Box::new(buffer.clone())));
    (Job::new(1, None, part, args.as_object().unwrap().clone(), Arc::default(), out), buffer)
}

/// Notes each read.
struct Watch(Faulty, Mutex<Vec<(u64, usize)>>);
impl Watch {
    fn new(size: u64) -> Watch {
        Watch(Faulty { dev: Arc::new(MemDev(vec![0; size as usize], 512)), bad: Vec::new(), slow: Vec::new() }, Mutex::default())
    }
}
impl Dev for Watch {
    fn size(&self) -> u64 {
        self.0.size()
    }
    fn sector(&self) -> u32 {
        self.0.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let mut reads = self.1.lock().unwrap();
        if reads.len() < 100_000 {
            reads.push((offset, buf.len()));
        }
        drop(reads);
        self.0.read_at(offset, buf)
    }
}

fn inside(dev: &Watch, start: u64, length: u64, block: u64) {
    let reads = dev.1.lock().unwrap();
    assert!(!reads.is_empty());
    for (offset, len) in reads.iter() {
        assert_eq!(*len as u64, block);
        assert!(*offset >= start && offset + block <= start + length && (offset - start).is_multiple_of(block), "{offset}");
    }
}

#[test]
fn sequential_reads_in_order() {
    let dev = Watch::new(8 * MIB);
    let (j, out) = job(json!({"seconds": 1, "block": 65536, "depth": 1}), Some(PartRef { number: 1, start: MIB, length: 2 * MIB }));
    let done = speed_dev(&j, &dev).unwrap();
    inside(&dev, MIB, 2 * MIB, 65536);
    let first: Vec<u64> = dev.1.lock().unwrap().iter().take(33).map(|r| r.0).collect();
    let expected: Vec<u64> = (0..33).map(|n| MIB + n % 32 * 65536).collect();
    assert_eq!(first, expected);
    assert!(done["rate"].as_u64().unwrap() > 0 && done["iops"].as_u64().unwrap() > 0);
    assert!(done["us_50"].as_f64().unwrap() <= done["us_99"].as_f64().unwrap());
    assert!(done["us_99"].as_f64().unwrap() <= done["us_max"].as_f64().unwrap());
    let phases: Vec<Value> = out.events().iter().map(|e| e["phase"].clone()).collect();
    assert!(phases.contains(&json!("warmup")) && phases.contains(&json!("measure")));
}

#[test]
fn random_reads_stay_in_the_range() {
    let dev = Watch::new(4 * MIB);
    let (j, _) = job(json!({"kind": "random", "seconds": 1, "depth": 64}), None);
    let done = speed_dev(&j, &dev).unwrap();
    inside(&dev, 0, 4 * MIB, 4096);
    let mut places: Vec<u64> = dev.1.lock().unwrap().iter().map(|r| r.0).collect();
    places.sort_unstable();
    places.dedup();
    assert!(places.len() > 500);
    assert!(done["rate"].as_u64().unwrap() > 0);
}

#[test]
fn response_finds_the_slow_place() {
    let mut dev = Watch::new(MIB);
    dev.0.slow = vec![(64 * 4096, 4096, 30)];
    let (j, _) = job(json!({"kind": "response", "seconds": 1}), None);
    let done = speed_dev(&j, &dev).unwrap();
    let slowest = done["slowest"].as_array().unwrap();
    assert_eq!(slowest.len(), 20);
    assert_eq!(slowest[0]["offset"], 64 * 4096);
    assert!(slowest[0]["us"].as_f64().unwrap() >= 29_000.0);
    assert!(slowest.windows(2).all(|w| w[0]["us"].as_f64() >= w[1]["us"].as_f64()));
    assert!(done["us_max"].as_f64().unwrap() >= 29_000.0);
}

#[test]
fn the_curve_covers_the_range() {
    let dev = Watch::new(16 * MIB);
    let (j, out) = job(json!({"kind": "curve", "points": 5, "seconds": 1, "depth": 2}), None);
    let done = speed_dev(&j, &dev).unwrap();
    let rows = out.rows();
    let offsets: Vec<u64> = rows.iter().map(|r| r["offset"].as_u64().unwrap()).collect();
    assert_eq!(offsets.len(), 5);
    assert_eq!((offsets[0], offsets[4]), (0, 15 * MIB));
    assert!(offsets.windows(2).all(|w| w[0] < w[1]));
    assert!(rows.iter().all(|r| r["rate"].as_u64().unwrap() > 0));
    assert!(done["rate"].as_u64().unwrap() > 0);
    assert!(dev.1.lock().unwrap().iter().all(|(o, l)| o + *l as u64 <= 16 * MIB));
}

#[test]
fn a_stop_or_an_error_ends_a_speed_test() {
    let mut dev = Watch::new(4 * MIB);
    dev.0.slow = vec![(0, 4 * MIB, 5)];
    for kind in ["sequential", "curve"] {
        let (j, _) = job(json!({"kind": kind, "seconds": 60, "depth": 2}), None);
        let stop = j.stop.clone();
        let reads = || dev.1.lock().unwrap().len();
        // each thread can end the read that it has, and starts no other. A time says nothing on a PC with much work
        let at_stop = std::thread::scope(|scope| {
            let after = scope.spawn(|| {
                std::thread::sleep(Duration::from_millis(100));
                stop.store(true, Ordering::Relaxed);
                reads()
            });
            assert_eq!(speed_dev(&j, &dev).unwrap_err(), Fail::stopped(), "{kind}");
            after.join().unwrap()
        });
        assert!(reads() <= at_stop + 2, "{kind}: {} after {at_stop}", reads());
    }
    dev.0.slow.clear();
    dev.0.bad = vec![(0, 4 * MIB)];
    let (j, _) = job(json!({"seconds": 1}), None);
    assert_eq!(speed_dev(&j, &dev).unwrap_err().code, "io");
}

#[test]
fn arguments_of_speed_have_limits() {
    let dev = Watch::new(2 * MIB);
    let wrong = [
        json!({"kind": "write"}),
        json!({"seconds": 0}),
        json!({"seconds": 61}),
        json!({"block": 100}),
        json!({"block": 32 * MIB}),
        json!({"block": 4 * MIB}),
        json!({"block": 16 * MIB, "depth": 64}),
        json!({"depth": 0}),
        json!({"depth": 65}),
        json!({"kind": "response", "depth": 2}),
        json!({"kind": "curve", "points": 257}),
        json!({"kind": "curve", "points": 0}),
        json!({"folder": "x"}),
    ];
    for args in wrong {
        let (j, _) = job(args.clone(), None);
        assert_eq!(speed_dev(&j, &dev).unwrap_err().code, "protocol", "{args}");
    }
}

#[test]
fn percentiles_of_the_histogram() {
    assert_eq!(Histogram::default().percentile(50), None);
    let mut h = Histogram::default();
    let mut all = Vec::new();
    let mut seed = 88_172_645_463_325_252u64;
    for i in 0..20_000 {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        let v = seed % (1 << (i % 30 + 1));
        h.record(v);
        all.push(v);
    }
    all.sort_unstable();
    for percent in [1, 25, 50, 95, 99, 100] {
        let exact = all[(all.len() * percent as usize).div_ceil(100) - 1];
        let found = h.percentile(percent).unwrap();
        assert!(found >= exact && found <= exact + exact / 25 + 1, "{percent}: {found} for {exact}");
    }
    h.record(u64::MAX);
    assert_eq!(h.percentile(100), Some(u64::MAX));
}

#[test]
fn the_drive_keeps_free_space() {
    let gib = 1024 * MIB;
    assert!(room(gib, 2 * gib, 100 * gib));
    assert!(!room(gib, 2 * gib - 1, 100 * gib));
    // a small drive: 10 percent
    assert!(room(64 * MIB, 164 * MIB, 1000 * MIB));
    assert!(!room(64 * MIB, 163 * MIB, 1000 * MIB));
    assert!(!room(u64::MAX, u64::MAX - 1, u64::MAX));
}

/// A new empty folder that goes away at the end.
struct Folder(PathBuf);
impl Folder {
    fn new(name: &str) -> Folder {
        let p = std::env::temp_dir().join(format!("conqueror-{name}-{}", std::process::id()));
        std::fs::create_dir(&p).unwrap();
        Folder(p)
    }
    fn files(&self) -> Vec<String> {
        names(&self.0)
    }
}
impl Drop for Folder {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}
fn names(p: &Path) -> Vec<String> {
    std::fs::read_dir(p).unwrap().map(|e| e.unwrap().file_name().to_string_lossy().into_owned()).collect()
}

#[test]
fn the_file_test_leaves_no_file() {
    let folder = Folder::new("speed-file");
    std::fs::write(folder.0.join("keep.txt"), "keep").unwrap();
    let (j, out) = job(json!({"folder": folder.0, "size": 64 * MIB, "seconds": 1}), None);
    let done = run_file(&j).unwrap();
    assert_eq!(done["file_removed"], true);
    let written = done["written"].as_u64().unwrap();
    assert!(written > 64 * MIB && written <= 64 * MIB + RANDOM_WRITE_MOST, "{written}");
    let rows = out.rows();
    let kinds: Vec<&str> = rows.iter().map(|r| r["kind"].as_str().unwrap()).collect();
    assert_eq!(kinds, ["write", "read", "random_write", "random_read"]);
    for r in &rows {
        assert!(r["rate"].as_u64().unwrap() > 0 && r["iops"].as_u64().unwrap() > 0 && r["us_avg"].as_f64().unwrap() > 0.0, "{r}");
    }
    assert_eq!(folder.files(), ["keep.txt"]);
}

#[test]
fn a_stop_removes_the_file() {
    let folder = Folder::new("speed-stop");
    let (j, out) = job(json!({"folder": folder.0, "size": 64 * MIB, "seconds": 60}), None);
    let stop = j.stop.clone();
    let seen = out.clone();
    let after = std::thread::spawn(move || {
        let began = Instant::now();
        while seen.events().is_empty() && began.elapsed() < Duration::from_secs(10) {
            std::thread::sleep(Duration::from_millis(5));
        }
        stop.store(true, Ordering::Relaxed);
    });
    assert_eq!(run_file(&j).unwrap_err(), Fail::stopped());
    after.join().unwrap();
    assert!(folder.files().is_empty(), "{:?}", folder.files());
}

#[test]
fn a_kill_removes_the_file() {
    let folder = Folder::new("speed-kill");
    let mut child = Command::new(env!("CARGO_BIN_EXE_ConquerorDisk")).arg("serve").stdin(Stdio::piped()).stdout(Stdio::null()).spawn().unwrap();
    let request = json!({"v": 1, "id": 1, "req": "read", "op": "speed_file", "args": {"folder": folder.0, "size": 64 * MIB, "seconds": 60}});
    writeln!(child.stdin.as_mut().unwrap(), "{request}").unwrap();
    let began = Instant::now();
    // Linux: the file has no name after the open
    while cfg!(windows) && folder.files().is_empty() && began.elapsed() < Duration::from_secs(10) {
        std::thread::sleep(Duration::from_millis(5));
    }
    let seen = folder.files();
    child.kill().unwrap();
    child.wait().unwrap();
    if cfg!(windows) {
        assert!(seen.len() == 1 && seen[0].starts_with("conqueror-speed-") && seen[0].ends_with(".tmp"), "{seen:?}");
    }
    while !folder.files().is_empty() {
        assert!(began.elapsed() < Duration::from_secs(12), "{:?}", folder.files());
        std::thread::sleep(Duration::from_millis(20));
    }
}

#[test]
fn arguments_of_the_file_test() {
    let folder = Folder::new("speed-args");
    std::fs::write(folder.0.join("a"), "a").unwrap();
    let check = |args: Value, code: &str| {
        let (j, _) = job(args.clone(), None);
        assert_eq!(run_file(&j).unwrap_err().code, code, "{args}");
    };
    check(json!({}), "protocol");
    check(json!({"folder": "relative"}), "protocol");
    check(json!({"folder": folder.0.join("a")}), "protocol");
    check(json!({"folder": folder.0.join("none")}), "io");
    check(json!({"folder": folder.0, "size": 64 * MIB - 1}), "protocol");
    check(json!({"folder": folder.0, "size": 9u64 << 30}), "protocol");
    check(json!({"folder": folder.0, "seconds": 0}), "protocol");
    check(json!({"folder": folder.0, "block": 1}), "protocol");
    assert_eq!(folder.files(), ["a"]);
}

#[test]
fn speed_through_the_server() {
    let folder = Folder::new("speed-serve");
    let image = folder.0.join("disk.img");
    std::fs::write(&image, vec![0u8; 2 * MIB as usize]).unwrap();
    let request = json!({"v": 1, "id": 4, "req": "read", "op": "speed", "disk": {"image": image}, "args": {"kind": "random", "seconds": 1}});
    let buffer = Buffer::default();
    let out: Out = Arc::new(Mutex::new(Box::new(buffer.clone())));
    let (reader, mut writer) = io::pipe().unwrap();
    let server = std::thread::spawn(move || conqueror_disk::serve::serve(reader, out, true));
    writeln!(writer, "{request}").unwrap();
    let began = Instant::now();
    while !buffer.events().iter().any(|e| e["event"] == "done" || e["event"] == "error") {
        assert!(began.elapsed() < Duration::from_secs(10));
        std::thread::sleep(Duration::from_millis(10));
    }
    drop(writer);
    server.join().unwrap();
    let last = buffer.events().pop().unwrap();
    assert_eq!(last["event"], "done", "{last}");
    assert!(last["rate"].as_u64().unwrap() > 0);
}
