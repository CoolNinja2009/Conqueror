use std::io::{self, Write};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use conqueror_disk::dev::{Dev, Faulty, MemDev};
use conqueror_disk::job::{DiskRef, Fail, Job, Out, PartRef};
use conqueror_disk::scan::{scan_dev, verifier, Verify};
use serde_json::{json, Value};

const KIB: u64 = 1024;
const BLOCK: u64 = 64 * KIB;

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
        String::from_utf8(self.0.lock().unwrap().clone()).unwrap().lines().map(|l| serde_json::from_str(l).unwrap()).collect()
    }
}

fn job(args: Value, part: Option<PartRef>) -> (Job, Buffer) {
    let buffer = Buffer::default();
    let out: Out = Arc::new(Mutex::new(Box::new(buffer.clone())));
    let disk = DiskRef { image: Some((String::new(), 512)), ..Default::default() };
    (Job::new(1, Some(disk), part, args.as_object().unwrap().clone(), Arc::default(), out), buffer)
}

fn faulty(size: u64, sector: u32, bad: &[(u64, u64)]) -> Faulty {
    Faulty { dev: Arc::new(MemDev(vec![0; size as usize], sector)), bad: bad.to_vec(), slow: Vec::new() }
}

/// The time of each block, by its index. It proves that no block comes two times.
fn times(events: &[Value], blocks: u64) -> Vec<f64> {
    let mut all = vec![None; blocks as usize];
    for e in events.iter().filter(|e| e["event"] == "row" && e.get("ms").is_some()) {
        let ms = e["ms"].as_array().unwrap();
        assert!(ms.len() <= 2000);
        for (n, v) in ms.iter().enumerate() {
            let i = e["at"].as_u64().unwrap() as usize + n;
            assert!(all[i].replace(v.as_f64().unwrap()).is_none(), "block {i} came two times");
        }
    }
    all.into_iter().map(|v| v.expect("a block is missing")).collect()
}

fn bad_rows(events: &[Value]) -> Vec<(u64, u64)> {
    let mut v: Vec<(u64, u64)> = events.iter().filter_map(|e| e.get("bad")).map(|b| (b["offset"].as_u64().unwrap(), b["length"].as_u64().unwrap())).collect();
    v.sort_unstable();
    v
}

fn merged(mut ranges: Vec<(u64, u64)>) -> Vec<(u64, u64)> {
    ranges.sort_unstable();
    let mut out: Vec<(u64, u64)> = Vec::new();
    for (o, l) in ranges {
        match out.last_mut() {
            Some(last) if o <= last.0 + last.1 => last.1 = last.1.max(o + l - last.0),
            _ => out.push((o, l)),
        }
    }
    out
}

#[test]
fn bad_ranges_are_exact() {
    let mut seed = 0x1234_5678_9abc_def1u64;
    let mut random = move |n: u64| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        seed % n
    };
    for round in 0..60 {
        let sector: u64 = if round % 3 == 0 { 4096 } else { 512 };
        let size = 2048 * KIB + random(8) * sector;
        let mode = if round % 2 == 0 { "read" } else { "butterfly" };
        let mut bad = Vec::new();
        for _ in 0..random(7) {
            // some ranges are on the limit between two blocks
            let at = if random(2) == 0 { (1 + random(30)) * BLOCK - 4 * sector } else { random(size / sector - 16) * sector };
            bad.push((at, (1 + random(8)) * sector));
        }
        if round == 0 {
            bad = vec![(0, sector), (size - sector, sector)];
        }
        let expected = merged(bad.clone());
        let (j, out) = job(json!({"mode": mode, "block": BLOCK}), None);
        let done = scan_dev(&j, &faulty(size, sector as u32, &bad), None).unwrap();
        let events = out.events();
        assert_eq!(bad_rows(&events), expected, "round {round} {mode}");
        let bytes: u64 = expected.iter().map(|r| r.1).sum();
        assert_eq!(done["bad_bytes"], bytes);
        assert_eq!(done["bad"], expected.len());
        assert_eq!(done["read"], size - bytes);
        let ms = times(&events, size.div_ceil(BLOCK));
        let mut failed = 0;
        for (i, v) in ms.iter().enumerate() {
            let from = i as u64 * BLOCK;
            let has_error = expected.iter().any(|(o, l)| *o < from + BLOCK && from < o + l);
            assert_eq!(*v < 0.0, has_error, "round {round} block {i}");
            failed += u64::from(has_error);
        }
        let counted: u64 = done["counts"].as_array().unwrap().iter().map(|c| c.as_u64().unwrap()).sum();
        assert_eq!(counted, ms.len() as u64 - failed);
    }
}

/// Notes the offset of each read. It can also stop to answer after some reads.
struct Watch {
    dev: Faulty,
    reads: AtomicU64,
    offsets: Mutex<Vec<u64>>,
    /// The number of good reads, and the error code of the system for all later ones.
    lost: Option<(u64, Option<i32>)>,
}
impl Watch {
    fn new(dev: Faulty) -> Watch {
        Watch { dev, reads: AtomicU64::new(0), offsets: Mutex::default(), lost: None }
    }
}
impl Dev for Watch {
    fn size(&self) -> u64 {
        self.dev.size()
    }
    fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let n = self.reads.fetch_add(1, Ordering::Relaxed);
        self.offsets.lock().unwrap().push(offset);
        match self.lost {
            Some((good, code)) if n >= good => Err(code.map_or_else(|| io::Error::other("gone"), io::Error::from_raw_os_error)),
            _ => self.dev.read_at(offset, buf),
        }
    }
}

#[test]
fn butterfly_reads_from_both_ends() {
    for blocks in [1u64, 2, 7, 8] {
        let dev = Watch::new(faulty(blocks * BLOCK, 512, &[]));
        let (j, out) = job(json!({"mode": "butterfly", "block": BLOCK}), None);
        scan_dev(&j, &dev, None).unwrap();
        times(&out.events(), blocks);
        let order: Vec<u64> = dev.offsets.lock().unwrap().iter().map(|o| o / BLOCK).collect();
        let expected: Vec<u64> = (0..blocks).map(|s| if s % 2 == 0 { s / 2 } else { blocks - 1 - s / 2 }).collect();
        assert_eq!(order, expected);
    }
}

#[test]
fn a_bad_block_has_a_limit() {
    let dev = Watch::new(faulty(4 * 1024 * KIB, 512, &[(1024 * KIB, 1024 * KIB)]));
    let (j, out) = job(json!({}), None);
    let done = scan_dev(&j, &dev, None).unwrap();
    assert_eq!(bad_rows(&out.events()), [(1024 * KIB, 1024 * KIB)]);
    assert_eq!(done["bad_bytes"], 1024 * KIB);
    // 2048 sectors are bad, but the search stops after 256 of them
    assert!(dev.reads.load(Ordering::Relaxed) < 700);
}

#[test]
fn a_disk_that_disappears_is_not_full_of_bad_blocks() {
    let code = if cfg!(windows) { 433 } else { 19 };
    for code in [Some(code), None] {
        let mut dev = Watch::new(faulty(64 * BLOCK, 512, &[]));
        dev.lost = Some((5, code));
        let (j, out) = job(json!({"block": BLOCK}), None);
        let e = scan_dev(&j, &dev, None).unwrap_err();
        assert_eq!(e.code, "io");
        let events = out.events();
        assert!(bad_rows(&events).is_empty(), "{code:?}");
        let ms: usize = events.iter().filter_map(|e| e["ms"].as_array()).map(Vec::len).sum();
        assert_eq!(ms, 5);
        assert!(dev.reads.load(Ordering::Relaxed) < 700);
    }
}

#[test]
fn a_bad_partition_on_a_good_disk_is_bad_blocks() {
    let part = PartRef { number: 1, start: 4 * BLOCK, length: 2 * BLOCK };
    let dev = faulty(16 * BLOCK, 512, &[(4 * BLOCK, 2 * BLOCK)]);
    let (j, out) = job(json!({"block": BLOCK}), Some(part));
    let done = scan_dev(&j, &dev, None).unwrap();
    assert_eq!(bad_rows(&out.events()), [(4 * BLOCK, 2 * BLOCK)]);
    assert_eq!(done["read"], 0);
    // when no place of the disk answers, the disk is gone
    let (j, _) = job(json!({"block": BLOCK}), None);
    let all = faulty(16 * BLOCK, 512, &[(0, 16 * BLOCK)]);
    assert_eq!(scan_dev(&j, &all, None).unwrap_err().code, "io");
}

#[test]
fn the_classes_follow_the_times() {
    let mut dev = faulty(8 * BLOCK, 512, &[]);
    let delays = [(1u64, 8u64), (2, 30), (3, 80), (4, 180), (5, 520)];
    dev.slow = delays.iter().map(|(b, ms)| (b * BLOCK, 512, *ms)).collect();
    let (j, out) = job(json!({"block": BLOCK}), None);
    let done = scan_dev(&j, &dev, None).unwrap();
    let events = out.events();
    let ms = times(&events, 8);
    for (b, delay) in delays {
        assert!(ms[b as usize] >= delay as f64 - 1.0, "{ms:?}");
    }
    let mut counts = [0u64; 6];
    for v in &ms {
        counts[[5.0, 20.0, 50.0, 150.0, 500.0].iter().position(|l| v < l).unwrap_or(5)] += 1;
    }
    assert_eq!(done["counts"], json!(counts));
    assert!(counts[5] >= 1);
    // the slow blocks do not stay until the end
    assert!(events.iter().filter(|e| e.get("ms").is_some()).count() >= 2);
}

#[test]
fn a_stop_ends_the_scan_soon() {
    let mut dev = faulty(512 * BLOCK, 512, &[(0, 512)]);
    dev.slow = vec![(0, 512 * BLOCK, 5)];
    let (j, out) = job(json!({"block": BLOCK}), None);
    let stop: Arc<AtomicBool> = j.stop.clone();
    let after = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(150));
        stop.store(true, Ordering::Relaxed);
        Instant::now()
    });
    let e = scan_dev(&j, &dev, None).unwrap_err();
    assert!(after.join().unwrap().elapsed() < Duration::from_millis(500));
    assert_eq!(e, Fail::stopped());
    let events = out.events();
    assert!(events.iter().any(|e| e.get("ms").is_some()));
    assert_eq!(bad_rows(&events), [(0, 512)]);
}

struct Fake(Vec<(u64, u64)>);
impl Verify for Fake {
    fn verify(&self, offset: u64, length: u64) -> io::Result<()> {
        if self.0.iter().any(|(o, l)| *o < offset + length && offset < o + l) { Err(io::Error::other("bad")) } else { Ok(()) }
    }
}

#[test]
fn verify_moves_no_data() {
    let dev = Watch::new(faulty(16 * BLOCK, 512, &[]));
    let (j, out) = job(json!({"mode": "verify", "block": BLOCK}), None);
    let done = scan_dev(&j, &dev, Some(&Fake(vec![(3 * BLOCK + 1024, 1024)]))).unwrap();
    assert_eq!(bad_rows(&out.events()), [(3 * BLOCK + 1024, 1024)]);
    assert_eq!(done["bad"], 1);
    assert_eq!(dev.reads.load(Ordering::Relaxed), 0);

    let (j, _) = job(json!({"mode": "verify"}), None);
    assert_eq!(scan_dev(&j, &dev, None).unwrap_err().code, "unsupported");
    let out: Out = Arc::new(Mutex::new(Box::new(Vec::new())));
    let real = Job::new(1, Some(DiskRef::default()), None, Default::default(), Arc::default(), out);
    let dev: Arc<dyn Dev> = Arc::new(MemDev(vec![0; 512], 512));
    assert_eq!(verifier(&real, &dev).err().unwrap().code, "unsupported");
}

#[test]
fn the_range_of_the_request() {
    let dev = faulty(32 * BLOCK, 512, &[]);
    let part = PartRef { number: 2, start: 8 * BLOCK, length: 5 * BLOCK + 512 };
    let (j, out) = job(json!({"block": BLOCK}), Some(part));
    assert_eq!(scan_dev(&j, &dev, None).unwrap()["read"], 5 * BLOCK + 512);
    times(&out.events(), 6);
    let (j, out) = job(json!({"block": BLOCK, "offset": BLOCK, "length": 2 * BLOCK}), None);
    assert_eq!(scan_dev(&j, &dev, None).unwrap()["read"], 2 * BLOCK);
    times(&out.events(), 2);
}

#[test]
fn arguments_have_limits() {
    let dev = faulty(32 * BLOCK, 512, &[]);
    let wrong = [
        json!({"mode": "write"}),
        json!({"mode": 1}),
        json!({"block": BLOCK - 512}),
        json!({"block": 32 * 1024 * KIB}),
        json!({"block": BLOCK + 100}),
        json!({"offset": 100}),
        json!({"length": 0}),
        json!({"length": 100}),
        json!({"offset": 32 * BLOCK}),
        json!({"offset": 512, "length": 32 * BLOCK}),
        json!({"offset": u64::MAX - 511, "length": 1024}),
        json!({"offset": -1}),
        json!({"speed": 1}),
    ];
    for args in wrong {
        let (j, _) = job(args.clone(), None);
        assert_eq!(scan_dev(&j, &dev, None).unwrap_err().code, "protocol", "{args}");
    }
    let (j, _) = job(json!({}), Some(PartRef { number: 1, start: 0, length: 64 * BLOCK }));
    assert_eq!(scan_dev(&j, &dev, None).unwrap_err().code, "protocol");
}

#[test]
fn through_the_server() {
    let path = std::env::temp_dir().join(format!("conqueror-scan-test-{}.img", std::process::id()));
    std::fs::write(&path, vec![0u8; 3 * 1024 * 1024]).unwrap();
    let mut input = String::new();
    for (id, mode) in [(1, "read"), (2, "verify"), (3, "butterfly")] {
        let r = json!({"v": 1, "id": id, "req": "read", "op": "scan", "disk": {"image": path, "sector": 512}, "args": {"mode": mode}});
        input.push_str(&format!("{r}\n"));
    }
    let buffer = Buffer::default();
    // the end of the input stops all reads, so the input stays open until the answers are there
    let (reader, mut writer) = io::pipe().unwrap();
    let out: Out = Arc::new(Mutex::new(Box::new(buffer.clone())));
    let server = std::thread::spawn(move || conqueror_disk::serve::serve(reader, out, true));
    writer.write_all(input.as_bytes()).unwrap();
    let began = Instant::now();
    while buffer.events().iter().filter(|e| e["event"] == "done" || e["event"] == "error").count() < 3 {
        assert!(began.elapsed() < Duration::from_secs(10));
        std::thread::sleep(Duration::from_millis(10));
    }
    drop(writer);
    server.join().unwrap();
    std::fs::remove_file(&path).unwrap();
    for e in buffer.events().iter().filter(|e| e["event"] == "done" || e["event"] == "error") {
        assert_eq!(e["event"], "done", "{e}");
        assert_eq!(e["read"], 3 * 1024 * 1024);
    }
}
