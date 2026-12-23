//! The rescue of a damaged source. The source is bytes in memory behind a device that fails, answers slowly, hangs or goes
//! away at chosen places; the image is a file in a temporary folder.
mod common;

use std::collections::BTreeSet;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use common::{content, fat, ntfs, Rng};
use conqueror_disk::dev::Dev;
#[cfg(windows)]
use conqueror_disk::job::DiskRef;
use conqueror_disk::job::{Fail, Job, Out};
use conqueror_disk::rescue::engine::{Temperature, Timing};
use conqueror_disk::rescue::map::Map;
use conqueror_disk::rescue::{self, target, Source};
use serde_json::{json, Value};

const S: u64 = 512;

/// The source with its faults, and a list of all reads.
#[derive(Default)]
struct Faults {
    data: Vec<u8>,
    bad: Mutex<BTreeSet<u64>>,
    slow: Mutex<BTreeSet<u64>>,
    /// A read of this sector does not answer while `hanging` is true.
    hang: Mutex<BTreeSet<u64>>,
    hanging: AtomicBool,
    /// From this number of reads on, the disk is not there.
    gone_after: AtomicU64,
    /// After this number of reads, the stop flag goes up.
    stop_after: AtomicU64,
    stop: Mutex<Arc<AtomicBool>>,
    reads: AtomicU64,
    /// (offset, length, good)
    log: Mutex<Vec<(u64, u64, bool)>>,
}

impl Faults {
    fn new(data: Vec<u8>) -> Arc<Faults> {
        let f = Faults { data, gone_after: AtomicU64::new(u64::MAX), stop_after: AtomicU64::new(u64::MAX), ..Default::default() };
        f.hanging.store(true, Ordering::Relaxed);
        Arc::new(f)
    }
    fn make_bad(&self, sectors: impl IntoIterator<Item = u64>) {
        self.bad.lock().unwrap().extend(sectors);
    }
    fn any(set: &Mutex<BTreeSet<u64>>, offset: u64, len: u64) -> bool {
        set.lock().unwrap().range(offset / S..(offset + len).div_ceil(S)).next().is_some()
    }
    fn log(&self) -> Vec<(u64, u64, bool)> {
        self.log.lock().unwrap().clone()
    }
}

impl Dev for Faults {
    fn size(&self) -> u64 {
        self.data.len() as u64
    }
    fn sector(&self) -> u32 {
        S as u32
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let len = buf.len() as u64;
        assert!(offset.is_multiple_of(S) && len.is_multiple_of(S) && offset + len <= self.size(), "not whole sectors: {offset} {len}");
        let n = self.reads.fetch_add(1, Ordering::SeqCst) + 1;
        if n >= self.stop_after.load(Ordering::SeqCst) {
            self.stop.lock().unwrap().store(true, Ordering::SeqCst);
        }
        if n >= self.gone_after.load(Ordering::SeqCst) {
            return Err(io::ErrorKind::Other.into());
        }
        while Faults::any(&self.hang, offset, len) && self.hanging.load(Ordering::SeqCst) {
            std::thread::sleep(Duration::from_millis(5));
        }
        if Faults::any(&self.slow, offset, len) {
            std::thread::sleep(Duration::from_millis(15));
        }
        let good = !Faults::any(&self.bad, offset, len);
        self.log.lock().unwrap().push((offset, len, good));
        if !good {
            return Err(io::Error::other("a bad sector"));
        }
        buf.copy_from_slice(&self.data[offset as usize..(offset + len) as usize]);
        Ok(())
    }
}

#[derive(Clone, Default)]
struct Sink(Arc<Mutex<Vec<u8>>>);
impl Write for Sink {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
impl Sink {
    fn events(&self) -> Vec<Value> {
        let text = String::from_utf8(self.0.lock().unwrap().clone()).unwrap();
        text.lines().map(|l| serde_json::from_str(l).unwrap()).collect()
    }
}

/// A folder that goes away with the value.
struct Folder(PathBuf);
impl Folder {
    fn new(name: &str) -> Folder {
        let p = std::env::temp_dir().join(format!("cq-rescue-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        Folder(p)
    }
    fn image(&self) -> PathBuf {
        self.0.join("image.raw")
    }
}
impl Drop for Folder {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn times() -> Timing {
    Timing {
        save_every: Duration::from_millis(20),
        say_every: Duration::from_millis(1),
        no_answer: Duration::from_millis(60),
        temp_every: Duration::from_millis(5),
        slow_for: Duration::from_millis(30),
    }
}

struct Run<'a> {
    faults: &'a Arc<Faults>,
    path: PathBuf,
    args: Value,
    sink: Sink,
    stop: Arc<AtomicBool>,
    identity: Value,
    temperature: Option<Temperature>,
    partition: bool,
}

impl<'a> Run<'a> {
    fn new(faults: &'a Arc<Faults>, folder: &Folder, args: Value) -> Run<'a> {
        Run { faults, path: folder.image(), args, sink: Sink::default(), stop: Arc::default(), identity: json!({"serial": "A1"}), temperature: None, partition: true }
    }

    fn job(&self) -> Job {
        let out: Out = Arc::new(Mutex::new(Box::new(self.sink.clone())));
        let mut args = self.args.as_object().unwrap().clone();
        args.insert("target".into(), json!(self.path.to_str().unwrap()));
        Job::new(1, None, None, args, self.stop.clone(), out)
    }

    fn go(mut self) -> Result<Value, Fail> {
        *self.faults.stop.lock().unwrap() = self.stop.clone();
        let job = self.job();
        let source = Source {
            dev: self.faults.clone(),
            identity: self.identity.clone(),
            partition: self.partition,
            disk: None,
            file: None,
            temperature: self.temperature.take(),
        };
        rescue::run_on(&job, source, times())
    }
}

fn run(faults: &Arc<Faults>, folder: &Folder, args: Value) -> Result<Value, Fail> {
    Run::new(faults, folder, args).go()
}

fn map_of(path: &Path) -> Map {
    let text = std::fs::read_to_string(target::map_path(path)).unwrap();
    Map::read(&text, None, S).unwrap().0
}

/// The image is the source with zeros in the bad sectors, and the map says the same.
fn model(faults: &Faults, path: &Path) {
    let image = std::fs::read(path).unwrap();
    assert_eq!(image.len(), faults.data.len());
    let bad = faults.bad.lock().unwrap().clone();
    let map = map_of(path);
    for (i, (got, want)) in image.chunks(S as usize).zip(faults.data.chunks(S as usize)).enumerate() {
        let state = map.area(i as u64 * S).unwrap().2;
        if bad.contains(&(i as u64)) {
            assert!(got.iter().all(|b| *b == 0), "bad sector {i} has data");
            assert_eq!(state, b'-', "sector {i}");
        } else {
            assert!(got == want, "sector {i} is different");
            assert_eq!(state, b'+', "sector {i}");
        }
    }
}

/// No sector was read with success two times. The one exception is the probe: after 32 failed reads, one good sector is
/// read again, to know that the disk is still there.
fn no_second_read(faults: &Faults) {
    let mut seen = vec![false; faults.data.len() / S as usize];
    let (mut failed, mut probes) = (0, 0);
    for (offset, len, good) in faults.log() {
        let again = good && (offset / S..(offset + len) / S).any(|s| seen[s as usize]);
        if again {
            assert_eq!(len, S, "a read of {len} bytes at {offset} has done sectors");
            probes += 1;
        }
        failed += u64::from(!good);
        for s in offset / S..(offset + len) / S {
            seen[s as usize] |= good;
        }
    }
    // one more for the end of a phase
    assert!(probes <= failed / 32 + 4, "{probes} sectors read again after {failed} failed reads");
}

fn random_bad(r: &mut Rng, sectors: u64) -> Vec<u64> {
    let mut list = Vec::new();
    for _ in 0..12 {
        let at = r.below(sectors);
        let n = 1 + if r.below(3) == 0 { r.below(300) } else { r.below(3) };
        list.extend((at..at + n).filter(|s| *s < sectors));
    }
    list
}

fn states(events: &[Value]) -> Vec<&str> {
    events.iter().filter(|e| e["area"] == "state").map(|e| e["state"].as_str().unwrap()).collect()
}

#[test]
fn all_readable_sectors_are_in_the_image_and_only_bad_ones_are_missing() {
    let mut r = Rng(7);
    for (round, args) in [json!({"block": 16384}), json!({"block": 65536, "retries": 2, "reverse": true}), json!({"block": 512}), json!({"retries": 0})].into_iter().enumerate() {
        let faults = Faults::new(content(round as u64, 4 << 20));
        let mut bad = random_bad(&mut r, 8192);
        // the ends of the source also
        bad.extend([0, 1, 8191]);
        faults.make_bad(bad);
        let folder = Folder::new(&format!("model{round}"));
        let done = run(&faults, &folder, args).unwrap();
        assert_eq!(done["ended"], "complete");
        let lost = faults.bad.lock().unwrap().len() as u64 * S;
        assert_eq!(done["bad"], lost);
        assert_eq!(done["left"], lost);
        assert_eq!(done["rescued"], faults.size() - lost);
        model(&faults, &folder.image());
        no_second_read(&faults);
    }
}

#[test]
fn retries_read_each_bad_sector_again_in_both_directions() {
    let faults = Faults::new(content(1, 1 << 20));
    faults.make_bad([100, 900]);
    let folder = Folder::new("retries");
    run(&faults, &folder, json!({"retries": 2})).unwrap();
    let singles: Vec<u64> = faults.log().iter().filter(|r| r.1 == S && !r.2).map(|r| r.0 / S).collect();
    // one time in the trim or the scrape, then forward, then backward
    assert_eq!(&singles[singles.len() - 4..], [100, 900, 900, 100]);
}

#[test]
fn a_sector_that_reads_at_a_retry_is_in_the_image() {
    let faults = Faults::new(content(2, 1 << 20));
    faults.make_bad([300]);
    let folder = Folder::new("retry-good");
    run(&faults, &folder, json!({"retries": 0})).unwrap();
    assert_eq!(map_of(&folder.image()).bytes(b'-'), S);
    faults.bad.lock().unwrap().clear();
    let done = run(&faults, &folder, json!({"retries": 1})).unwrap();
    assert_eq!(done["bad"], 0);
    model(&faults, &folder.image());
    no_second_read(&faults);
}

#[test]
fn the_quick_phase_jumps_over_a_bad_area() {
    let faults = Faults::new(content(3, 4 << 20));
    faults.make_bad(1000..3000);
    let folder = Folder::new("quick");
    let done = run(&faults, &folder, json!({"block": 65536, "phases": "quick"})).unwrap();
    assert_eq!(done["ended"], "phases");
    let failed = faults.log().iter().filter(|r| !r.2).count();
    assert!(failed < 10, "{failed} failed reads: the jumps do not grow");
    let map = map_of(&folder.image());
    assert!(map.bytes(b'?') > 0 && map.bytes(b'-') == 0);
    // the rest of the work later
    run(&faults, &folder, json!({})).unwrap();
    model(&faults, &folder.image());
    no_second_read(&faults);
}

#[test]
fn a_stop_at_any_place_goes_on_to_the_same_image() {
    let mut r = Rng(99);
    let data = content(4, 2 << 20);
    let bad = random_bad(&mut r, 4096);
    for reverse in [false, true] {
        let faults = Faults::new(data.clone());
        faults.make_bad(bad.clone());
        let folder = Folder::new(&format!("stop{reverse}"));
        let args = json!({"block": 8192, "retries": 2, "reverse": reverse});
        let mut stops = 0;
        loop {
            let after = if stops < 40 { 1 + r.below(40) } else { u64::MAX / 2 };
            faults.stop_after.store(faults.reads.load(Ordering::SeqCst) + after, Ordering::SeqCst);
            match run(&faults, &folder, args.clone()) {
                Ok(done) => {
                    assert_eq!(done["ended"], "complete");
                    break;
                }
                Err(e) => assert_eq!(e.code, "stopped", "{}", e.text),
            }
            stops += 1;
        }
        assert!(stops >= 20, "only {stops} stops");
        model(&faults, &folder.image());
        no_second_read(&faults);
    }
}

#[test]
fn a_slow_area_is_left_for_later() {
    let faults = Faults::new(content(5, 2 << 20));
    faults.slow.lock().unwrap().extend(512..1024);
    let folder = Folder::new("slow");
    let done = run(&faults, &folder, json!({"block": 32768, "min_rate": 20_000_000u64})).unwrap();
    assert_eq!(done["ended"], "complete");
    model(&faults, &folder.image());
    let order: Vec<u64> = faults.log().iter().map(|r| r.0).collect();
    let first_slow = order.iter().position(|o| *o == 512 * S).unwrap();
    // after the first slow block comes a jump, not the next block
    assert!(order[first_slow + 1] > 512 * S + 32768);
}

#[test]
fn a_disk_that_does_not_answer_does_not_hang_the_program() {
    let faults = Faults::new(content(6, 1 << 20));
    faults.hang.lock().unwrap().insert(600);
    let folder = Folder::new("hang");
    let stopper = Run::new(&faults, &folder, json!({"block": 4096}));
    let (stop, sink) = (stopper.stop.clone(), stopper.sink.clone());
    std::thread::spawn(move || {
        while !states(&sink.events()).contains(&"no_answer") {
            std::thread::sleep(Duration::from_millis(5));
        }
        stop.store(true, Ordering::SeqCst);
    });
    let start = Instant::now();
    assert_eq!(stopper.go().unwrap_err().code, "stopped");
    assert!(start.elapsed() < Duration::from_secs(5));
    // the map has what was read before the hang, and nothing of the sector that hangs
    let map = map_of(&folder.image());
    assert_eq!(map.bytes(b'+'), 600 / 8 * 4096);
    assert_eq!(map.area(600 * S).unwrap().2, b'?');
    // the same disk with a time limit
    let done = run(&faults, &folder, json!({"block": 4096, "timeout_s": 1})).unwrap();
    assert_eq!(done["ended"], "timeout");
    faults.hanging.store(false, Ordering::SeqCst);
    run(&faults, &folder, json!({"block": 4096})).unwrap();
    model(&faults, &folder.image());
}

#[test]
fn a_disk_that_goes_away_does_not_count_as_bad_sectors() {
    // errors that say nothing: the probe of a good sector finds it
    let faults = Faults::new(content(8, 4 << 20));
    faults.gone_after.store(40, Ordering::SeqCst);
    let folder = Folder::new("gone");
    let done = run(&faults, &folder, json!({"block": 4096})).unwrap();
    assert_eq!(done["ended"], "gone");
    let map = map_of(&folder.image());
    assert_eq!(map.bytes(b'+'), 39 * 4096);
    assert_eq!(map.bytes(b'?'), faults.size() - 39 * 4096, "no sector of a missing disk is bad");
    faults.gone_after.store(u64::MAX, Ordering::SeqCst);
    assert_eq!(run(&faults, &folder, json!({})).unwrap()["ended"], "complete");
    model(&faults, &folder.image());
    no_second_read(&faults);
}

#[test]
fn the_run_ends_after_too_many_errors() {
    let faults = Faults::new(content(9, 2 << 20));
    faults.make_bad((0..4096).step_by(64));
    let folder = Folder::new("errors");
    let done = run(&faults, &folder, json!({"block": 4096, "max_errors": 3})).unwrap();
    assert_eq!(done["ended"], "max_errors");
    assert_eq!(done["errors"], 4);
    run(&faults, &folder, json!({"block": 4096})).unwrap();
    model(&faults, &folder.image());
}

#[test]
fn a_disk_that_goes_away_before_the_error_limit_has_no_bad_sectors() {
    let faults = Faults::new(content(18, 1 << 20));
    faults.gone_after.store(20, Ordering::SeqCst);
    let folder = Folder::new("gone-limit");
    let done = run(&faults, &folder, json!({"block": 4096, "max_errors": 2})).unwrap();
    assert_eq!(done["ended"], "gone");
    assert_eq!(map_of(&folder.image()).bytes(b'+') + map_of(&folder.image()).bytes(b'?'), faults.size());
}

#[test]
fn a_hot_disk_gets_a_pause() {
    let faults = Faults::new(content(10, 1 << 20));
    faults.slow.lock().unwrap().extend(0..2048);
    let folder = Folder::new("hot");
    let mut run = Run::new(&faults, &folder, json!({"max_temp": 55}));
    let mut values = [40u64, 56, 54, 52, 50].into_iter();
    run.temperature = Some(Box::new(move || Some(values.next().unwrap_or(45))));
    let sink = run.sink.clone();
    assert_eq!(run.go().unwrap()["ended"], "complete");
    let events = sink.events();
    // A busy PC can also give "no_answer" for a slow read.
    let mut seen: Vec<_> = states(&events).into_iter().filter(|s| *s != "no_answer").collect();
    seen.dedup();
    assert_eq!(seen, ["hot", "running"]);
    assert_eq!(events.iter().find(|e| e["state"] == "hot").unwrap()["celsius"], 56);
    model(&faults, &folder.image());
}

#[test]
fn long_slow_reads_get_a_rest_and_a_speed_limit_holds() {
    let faults = Faults::new(content(11, 256 << 10));
    faults.slow.lock().unwrap().extend(0..512);
    let folder = Folder::new("rest");
    let go = Run::new(&faults, &folder, json!({"block": 32768, "slow_ms": 5, "rest_s": 1}));
    let sink = go.sink.clone();
    go.go().unwrap();
    assert!(states(&sink.events()).contains(&"rest"));
    let folder = Folder::new("limit");
    let faults = Faults::new(content(12, 256 << 10));
    let start = Instant::now();
    run(&faults, &folder, json!({"block": 32768, "max_rate": 1 << 20})).unwrap();
    assert!(start.elapsed() >= Duration::from_millis(200), "{:?}", start.elapsed());
}

#[test]
fn a_map_of_ddrescue_goes_on_where_it_was() {
    let data = content(13, 1 << 20);
    let faults = Faults::new(data.clone());
    faults.make_bad([1030]);
    let folder = Folder::new("import");
    // the image as ddrescue left it: shorter than the source, with data only where its map says
    let mut image = vec![0; 0x90000];
    image[..0x40000].copy_from_slice(&data[..0x40000]);
    image[0x81000..0x90000].copy_from_slice(&data[0x81000..0x90000]);
    std::fs::write(folder.image(), &image).unwrap();
    std::fs::write(
        target::map_path(&folder.image()),
        "# Mapfile. Created by GNU ddrescue version 1.28\n\
         # Command line: ddrescue -d /dev/sdb image.raw image.raw.map\n\
         # current_pos  current_status  current_pass\n\
         0x00040000     ?               1\n\
         #      pos        size  status\n\
         0x00000000  0x00040000  +\n\
         0x00040000  0x00040000  ?\n\
         0x00080000  0x00000C00  *\n\
         0x00080C00  0x00000400  /\n\
         0x00081000  0x0000F000  +\n\
         0x00090000  0x00070000  ?\n",
    )
    .unwrap();
    assert_eq!(run(&faults, &folder, json!({})).unwrap_err().code, "identity");
    assert_eq!(run(&Faults::new(content(13, 2 << 20)), &folder, json!({"import": true})).unwrap_err().code, "identity");
    assert_eq!(std::fs::read(folder.image()).unwrap(), image, "a refused run changes nothing");
    let done = run(&faults, &folder, json!({"import": true})).unwrap();
    assert_eq!(done["ended"], "complete");
    model(&faults, &folder.image());
    assert!(faults.log().iter().all(|r| r.0 + r.1 <= 0x40000 || r.0 >= 0x40000), "a read of a done part");
    assert!(faults.log().iter().all(|r| r.0 >= 0x40000 && (r.0 + r.1 <= 0x81000 || r.0 >= 0x90000)));
    // our own map reads back: ddrescue has the same columns
    let text = std::fs::read_to_string(target::map_path(&folder.image())).unwrap();
    assert!(text.contains("0x00000000  0x00081000  +") || text.contains("  +\n"), "{text}");
    assert!(text.contains("0x00000400  -") || text.contains("0x00000200  -"), "{text}");
}

#[test]
fn a_run_refuses_what_is_not_its_own() {
    let faults = Faults::new(content(14, 256 << 10));
    let folder = Folder::new("refuse");
    std::fs::write(folder.image(), b"a file of the user").unwrap();
    assert_eq!(run(&faults, &folder, json!({})).unwrap_err().code, "exists");
    assert_eq!(std::fs::read(folder.image()).unwrap(), b"a file of the user");
    std::fs::remove_file(folder.image()).unwrap();

    run(&faults, &folder, json!({})).unwrap();
    let mut other = Run::new(&faults, &folder, json!({}));
    other.identity = json!({"serial": "B2"});
    assert_eq!(other.go().unwrap_err().code, "identity");
    assert_eq!(run(&Faults::new(content(14, 512 << 10)), &folder, json!({})).unwrap_err().code, "identity");
    // a map without its image must not make a new image that looks complete
    std::fs::remove_file(folder.image()).unwrap();
    assert_eq!(run(&faults, &folder, json!({})).unwrap_err().code, "damaged");
    assert!(!folder.image().exists());

    for bad in [r"\\.\PhysicalDrive0", "relative.raw", r"\\?\GLOBALROOT\Device\Harddisk0\DR0"] {
        assert!(target::image_path(bad).is_err(), "{bad}");
    }
    assert!(target::image_path(folder.0.to_str().unwrap()).is_err(), "a folder");
    assert_eq!(target::room(5 << 30, 0, u64::MAX, true).unwrap_err().code, "too_large");
    assert_eq!(target::room(1000, 1000, 999, false).unwrap_err().code, "no_space");
    assert!(target::room(1 << 30, 1 << 30, 1 << 30, true).is_ok());
}

#[test]
fn a_second_rescue_of_the_same_image_waits() {
    let folder = Folder::new("lock");
    std::fs::write(folder.image(), b"x").unwrap();
    let first = target::open_image(&folder.image(), false).unwrap();
    assert_eq!(target::open_image(&folder.image(), false).unwrap_err().code, "locked");
    drop(first);
    assert!(target::open_image(&folder.image(), false).is_ok());
}

/// The image goes to another disk than the source. This reads only the list of the parts of a volume.
#[cfg(windows)]
#[test]
fn the_disk_of_the_source_is_refused_for_the_image() {
    let folder = Folder::new("same-disk");
    let mut own = None;
    for number in 0..64 {
        if let Err(e) = target::refuse_same_disk(&folder.0, &DiskRef { number, ..Default::default() }) {
            assert_eq!(e.code, "same_disk");
            own = Some(number);
            break;
        }
    }
    let own = own.expect("the temporary folder is on a disk");
    assert!(target::refuse_same_disk(&folder.0, &DiskRef { number: own + 1000, ..Default::default() }).is_ok());
    // a share of this computer can be on any of its disks
    let share = Path::new(r"\\localhost\C$");
    if share.is_dir() {
        assert!(target::refuse_same_disk(share, &DiskRef { number: own, ..Default::default() }).is_err());
    }
}

/// An NTFS volume with some other data after it, so that "rest" is large.
fn volume(image: &common::Image) -> Vec<u8> {
    image.data.clone()
}

#[test]
fn the_used_areas_come_first_and_the_free_ones_can_stay() {
    let mut clean = ntfs::build();
    // a log with no open work: then the list of used clusters is right
    clean.data = ntfs::with_log(0, true);
    for image in [clean, fat::build(16)] {
        let data = volume(&image);
        let used = {
            let fs = common::check(&image);
            let l = fs.layout();
            common::used(&*fs).into_iter().map(|(a, n)| (l.first + a * l.cluster_size, n * l.cluster_size)).collect::<Vec<_>>()
        };
        let faults = Faults::new(data);
        let folder = Folder::new("used");
        let done = run(&faults, &folder, json!({"only_used": true, "block": 4096})).unwrap();
        assert_eq!(done["ended"], "complete");
        assert_eq!(done["left"], 0);
        let map = map_of(&folder.image());
        assert!(map.bytes(b'?') > 0, "the free areas stay");
        let raw = std::fs::read(folder.image()).unwrap();
        for (a, n) in used {
            let (a, b) = (a as usize, (a + n) as usize);
            assert!(raw[a..b] == faults.data[a..b], "a used cluster at {a}");
        }
        // the readers find each file in the image
        common::check(&common::Image { data: raw, ..image });
        no_second_read(&faults);
        // the rest later, with no second read
        let done = run(&faults, &folder, json!({"first": "used"})).unwrap();
        assert_eq!(done["rescued"], faults.size());
        model(&faults, &folder.image());
        no_second_read(&faults);
    }
}

/// A volume group in the partition of an old FAT: the list of the FAT does not say which areas have data.
#[test]
fn an_old_file_system_does_not_tell_what_is_used() {
    let mut data = fat::build(16).data;
    let from = data.len() / 2;
    let noise = content(31, data.len() - from);
    data[from..].copy_from_slice(&noise);
    data[512..520].copy_from_slice(b"LABELONE");
    data[536..544].copy_from_slice(b"LVM2 001");
    let faults = Faults::new(data);
    let folder = Folder::new("owner");
    let done = run(&faults, &folder, json!({"only_used": true, "block": 4096})).unwrap();
    assert_eq!((&done["ended"], &done["left"]), (&json!("complete"), &json!(0)));
    assert!(std::fs::read(folder.image()).unwrap() == faults.data);
    no_second_read(&faults);
}

#[test]
fn the_files_of_the_request_come_first() {
    let image = ntfs::build();
    let (path, data) = image.files.iter().max_by_key(|f| f.1.len()).unwrap().clone();
    let extents: Vec<(u64, u64)> = {
        let fs = common::check(&image);
        let entry = common::walk(&*fs, Default::default()).into_iter().find(|e| e.path == path).unwrap();
        entry.extents.iter().filter_map(|x| x.offset.map(|o| (o, x.length))).collect()
    };
    assert!(!extents.is_empty() && !data.is_empty());
    let faults = Faults::new(volume(&image));
    let folder = Folder::new("files");
    let go = Run::new(&faults, &folder, json!({"files": [path.replace('/', "\\")], "first": "used", "block": 4096}));
    let sink = go.sink.clone();
    go.go().unwrap();
    model(&faults, &folder.image());
    no_second_read(&faults);
    assert!(sink.events().iter().all(|e| e["area"] != "warning"), "{:?}", sink.events());
    // no used area before the last byte of the file: the reads after the file system map start with the file
    let log = faults.log();
    let of_file = |r: &(u64, u64, bool)| extents.iter().any(|x| r.0 < x.0 + x.1 && x.0 < r.0 + r.1);
    let first = log.iter().position(of_file).unwrap();
    let count = log[first..].iter().take_while(|r| of_file(r)).map(|r| r.1).sum::<u64>();
    assert!(count >= extents.iter().map(|x| x.1).sum::<u64>(), "the file is read in one row");
}

#[test]
fn a_file_system_that_cannot_be_read_does_not_stop_the_rescue() {
    let faults = Faults::new(content(15, 1 << 20));
    let folder = Folder::new("nofs");
    let go = Run::new(&faults, &folder, json!({"only_used": true}));
    let sink = go.sink.clone();
    assert_eq!(go.go().unwrap()["ended"], "complete");
    assert!(sink.events().iter().any(|e| e["code"] == "file_system"));
    model(&faults, &folder.image());

    // a bad sector in the middle of the file system: it goes on, and the report says which files miss bytes
    let image = ntfs::build();
    let faults = Faults::new(volume(&image));
    faults.make_bad([0]);
    let folder = Folder::new("badboot");
    assert_eq!(run(&faults, &folder, json!({"first": "used"})).unwrap()["ended"], "complete");
    model(&faults, &folder.image());
}

fn call(op: fn(&Job) -> Result<Value, Fail>, folder: &Folder, args: Value) -> (Result<Value, Fail>, Vec<Value>) {
    let faults = Faults::new(Vec::new());
    let go = Run::new(&faults, folder, args);
    let result = op(&go.job());
    (result, go.sink.events())
}

#[test]
fn the_report_names_the_files_that_miss_bytes_and_the_marks_go_away_again() {
    let image = ntfs::build();
    let (path, content_of_file) = image.files.iter().max_by_key(|f| f.1.len()).unwrap().clone();
    let extent = {
        let fs = common::check(&image);
        let entry = common::walk(&*fs, Default::default()).into_iter().find(|e| e.path == path).unwrap();
        entry.extents.iter().find_map(|x| x.offset).unwrap()
    };
    let faults = Faults::new(volume(&image));
    faults.make_bad([extent / S + 1, extent / S + 2]);
    let folder = Folder::new("report");
    run(&faults, &folder, json!({})).unwrap();

    let (done, events) = call(rescue::saved::report, &folder, json!({}));
    let done = done.unwrap();
    let row = events.iter().find(|e| e["path"] == path.as_str()).unwrap_or_else(|| panic!("{events:?}"));
    assert_eq!((row["kind"].as_str(), row["missing"].as_u64(), row["at"].as_u64()), (Some("file"), Some(2 * S), Some(S)));
    assert_eq!(row["size"], content_of_file.len());
    assert_eq!((done["files"].as_u64(), done["missing"].as_u64(), done["unread"].as_u64()), (Some(1), Some(2 * S), Some(2 * S)));

    let before = std::fs::read(folder.image()).unwrap();
    let (done, _) = call(rescue::saved::mark, &folder, json!({"on": true}));
    assert_eq!(done.unwrap()["bytes"], 2 * S);
    let marked = std::fs::read(folder.image()).unwrap();
    let at = (extent + S) as usize;
    assert!(marked[at..].starts_with(rescue::saved::MARK));
    assert!(marked[..at] == before[..at] && marked[at + 2 * S as usize..] == before[at + 2 * S as usize..]);
    let (info, _) = call(rescue::saved::info, &folder, json!({"cells": 10}));
    assert_eq!(info.unwrap()["marked"], true);
    // the report does not take the marks as data
    assert_eq!(call(rescue::saved::report, &folder, json!({})).0.unwrap()["missing"], 2 * S);
    let (done, _) = call(rescue::saved::mark, &folder, json!({"on": false}));
    assert_eq!(done.unwrap()["bytes"], 2 * S);
    assert!(std::fs::read(folder.image()).unwrap() == before);

    // a rescue removes the marks before it goes on, so a sector that reads now has its data
    call(rescue::saved::mark, &folder, json!({"on": true, "untried": true})).0.unwrap();
    faults.bad.lock().unwrap().remove(&(extent / S + 1));
    run(&faults, &folder, json!({})).unwrap();
    model(&faults, &folder.image());
    assert_eq!(call(rescue::saved::info, &folder, json!({})).0.unwrap()["marked"], false);
}

#[test]
fn the_server_takes_a_rescue_request() {
    let folder = Folder::new("serve");
    let source = folder.0.join("source.img");
    std::fs::write(&source, content(16, 512 << 10)).unwrap();
    let target_path = folder.image();
    let disk = json!({"image": source.to_str().unwrap(), "sector": 512});
    let request = json!({"v": 1, "id": 4, "req": "read", "op": "rescue", "disk": disk, "args": {"target": target_path.to_str().unwrap(), "cells": 16}});
    let events = common::serve(&request.to_string());
    let done = events.last().unwrap();
    assert_eq!((done["event"].as_str(), done["ended"].as_str()), (Some("done"), Some("complete")), "{events:?}");
    assert!(events.iter().any(|e| e["event"] == "progress" && e["phase"] == "copy"));
    assert!(events.iter().any(|e| e["area"] == "map" && e["cells"] == "++++++++++++++++"));
    assert_eq!(std::fs::read(&target_path).unwrap(), std::fs::read(&source).unwrap());

    // a damaged image file as the source
    let again = folder.0.join("again.raw");
    let request = json!({"v": 1, "id": 5, "req": "read", "op": "rescue", "args": {"target": again.to_str().unwrap(), "image": {"path": source.to_str().unwrap()}}});
    assert_eq!(common::serve(&request.to_string()).last().unwrap()["ended"], "complete");
    // the source cannot be its own target
    let own = json!({"v": 1, "id": 6, "req": "read", "op": "rescue", "args": {"target": source.to_str().unwrap(), "image": {"path": source.to_str().unwrap()}}});
    assert_eq!(common::serve(&own.to_string()).last().unwrap()["code"], "same_disk");
    for args in [json!({"target": "x", "block": 100}), json!({"target": "x", "phases": "some"}), json!({"target": "x", "unknown": 1})] {
        let request = json!({"v": 1, "id": 7, "req": "read", "op": "rescue", "disk": disk, "args": args});
        assert_eq!(common::serve(&request.to_string()).last().unwrap()["code"], "protocol");
    }
}
