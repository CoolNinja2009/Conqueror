//! The review of `media_multi` and `win_usb`: faults that were in the first version. The disks are in memory, scripts stand in the place of
//! dism and bcdboot, and folders stand in the place of the volumes.
#![cfg(feature = "devtools")]
use std::time::{Duration, Instant};

use conqueror_disk::media::grub;
use serde_json::json;

mod common;
mod media_common;
mod write_common;
use media_common::*;
use write_common::{dirt, Fake, MIB};

/// The menu has `if [ ... ]`, which is a command of the module `test`. Without it the menu is empty.
#[test]
fn a_grub_without_the_command_of_the_menu() {
    let few: Vec<&str> = MODULES.iter().copied().filter(|m| *m != "test").collect();
    let read = |m: &[&str]| grub::read(&grub("/boot/grub", "", m, 4), 0x8664).unwrap();
    assert!(read(&MODULES).fits() && !read(&few).fits());
}

/// Each module says that it has 65535 sections, and it has one.
#[test]
fn a_grub_that_costs_time() {
    let mut m = vec![0u8; 24];
    common::put(&mut m, 0, b"mimg");
    let mut one = vec![0u8; 136];
    common::p32(&mut one, 4, 136);
    common::put(&mut one, 8, b"\x7FELF\x02\x01\x01");
    common::p64(&mut one, 8 + 40, 64);
    common::p16(&mut one, 8 + 58, 64);
    common::p16(&mut one, 8 + 60, 65535);
    let n = (8 << 20) / one.len();
    (0..n).for_each(|_| m.extend(&one));
    let end = m.len() as u64;
    common::p64(&mut m, 8, 24);
    common::p64(&mut m, 16, end);
    let b = pe(&[(b"mods", m)], "x");
    let from = Instant::now();
    assert!(grub::read(&b, 0x8664).unwrap().modules.is_empty());
    assert!(from.elapsed() < Duration::from_secs(2), "{:?}", from.elapsed());
}

/// A description with many images that have no end: each one was searched up to the end of the text.
#[test]
fn a_description_that_costs_time() {
    let text = "<IMAGE ".repeat(100_000);
    let from = Instant::now();
    assert!(conqueror_disk::media::wim::editions(&text).is_empty());
    assert!(from.elapsed() < Duration::from_secs(2), "{:?}", from.elapsed());
}

/// The sum of the place and this number has more than 64 bits, and it looked small.
#[test]
fn a_space_for_changes_that_no_disk_has() {
    let t = Tmp::new();
    let d = iso("LIVE", &[(".disk/info", b"Official Debian GNU/Linux Live 12 gnome"), ("boot/grub/grub.cfg", b"linux /live/vmlinuz boot=live\n"), ("EFI/boot/bootx64.efi", &efi(None)), ("live/vmlinuz", b"k"), ("live/filesystem.squashfs", b"x")]);
    let f = Fake::default();
    f.add("t0", dirt(150 * MIB), 512);
    let plan = f.run(&json!({"v": 1, "do": "plan", "op": "media_multi", "items": [{"file": t.write("a.iso", &d), "persist": u64::MAX - 16 * MIB + 1}], "targets": [f.request_disk("t0")]})).pop().unwrap();
    assert!(plan["can_apply"] == false && plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == "size" && c["status"] == "fail"), "{plan}");
}

#[cfg(windows)]
mod windows_on_a_usb_disk {
    use std::any::Any;
    use std::collections::BTreeMap;
    use std::path::{Path, PathBuf};
    use std::sync::atomic::Ordering;
    use std::sync::{Arc, Mutex};
    use std::time::Duration;

    use conqueror_disk::dev::Dev;
    use conqueror_disk::job::{Fail, Out};
    use conqueror_disk::uefi::Vars;
    use conqueror_disk::write::dev::{Facts, Mount, Sys, WriteDev};
    use conqueror_disk::write::pc_start::{Host, Mounted, Place, Volume, WinHost};
    use conqueror_disk::write::win_usb::{Attached, Installer};
    use conqueror_disk::write::{self, Control};
    use serde_json::{json, Value};

    use crate::media_common::*;
    use crate::write_common::{dirt, partitions, Fake, Sink, MIB};

    type Letters = Vec<(&'static str, &'static str)>;

    /// A PC that gives each new partition a drive letter.
    struct Pc {
        t: Tmp,
        disks: Fake,
        /// What the letters are when dism has written the files: (letter, folder). Before that they are S: and W:.
        later: Letters,
        formatted: Mutex<bool>,
        flushed: Mutex<Vec<String>>,
        no_flush: bool,
    }
    impl Pc {
        fn new(later: &[(&'static str, &'static str)]) -> Pc {
            let p = Pc { t: Tmp::new(), disks: Fake::default(), later: later.to_vec(), formatted: Mutex::new(false), flushed: Default::default(), no_flush: false };
            p.disks.add("t0", dirt(130 * MIB), 512);
            p.t.write("w.wim", &windows_wim(1));
            p.tool("dism", "mkdir \"%~dp0main\\Windows\\System32\" 2>nul");
            p.tool("bcdboot", "mkdir \"%~dp0efi\\EFI\\Boot\" 2>nul\r\necho x>\"%~dp0efi\\EFI\\Boot\\bootx64.efi\"");
            p
        }
        fn tool(&self, name: &str, work: &str) {
            self.t.write(&format!("{name}.cmd"), format!("@echo off\r\necho %*>>\"%~dp0{name}.txt\"\r\n{work}\r\nexit /b 0\r\n").as_bytes());
        }
        fn folder(&self, name: &str) -> String {
            std::fs::create_dir_all(self.t.0.join(name)).unwrap();
            self.t.path(name)
        }
        fn letters(&self) -> Letters {
            if self.t.0.join("dism.txt").exists() && !self.later.is_empty() { self.later.clone() } else { vec![("S:", "efi"), ("W:", "main")] }
        }
        fn said(&self, name: &str) -> Vec<String> {
            std::fs::read_to_string(self.t.path(name)).unwrap_or_default().lines().map(|l| l.trim().replace('"', "")).collect()
        }
        fn run(&self, r: &Value, control: &Arc<Control>) -> Value {
            let sink = Sink::default();
            let out: Out = Arc::new(Mutex::new(Box::new(sink.clone())));
            write::run(self, &r.to_string(), control, &out);
            let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap();
            serde_json::from_str(text.lines().last().unwrap()).unwrap()
        }
        fn request(&self) -> Value {
            json!({"v": 1, "do": "plan", "op": "win_usb", "targets": [self.disks.request_disk("t0")], "file": self.t.path("w.wim"), "index": 2})
        }
        fn apply(&self, control: &Arc<Control>) -> Value {
            let mut r = self.request();
            let plan = self.run(&r, &Default::default());
            assert!(plan["can_apply"] == true, "{plan}");
            r["do"] = json!("apply");
            r["plan"] = plan["plan"].clone();
            self.run(&r, control)
        }
    }
    impl WinHost for Pc {
        fn machine(&self) -> u16 {
            0x8664
        }
        fn volume(&self, _: &str, start: u64) -> Result<Option<Volume>, Fail> {
            let Some(n) = partitions(&self.disks.data("t0"), 512).iter().position(|p| p.0 == start) else { return Ok(None) };
            let name = ["efi", "main"][n];
            let fs = if n == 0 {
                "FAT32"
            } else if *self.formatted.lock().unwrap() {
                "NTFS"
            } else {
                ""
            };
            let letter = self.letters().iter().find(|l| l.1 == name).map(|l| l.0.to_string());
            Ok(Some(Volume { root: self.folder(name), fs: fs.into(), free: 1 << 40, letter }))
        }
        fn mount(&self, _: &Volume) -> Result<Box<dyn Mounted>, Fail> {
            panic!("each volume has a letter")
        }
        fn bcdboot(&self) -> PathBuf {
            self.t.0.join("bcdboot.cmd")
        }
        fn bcdedit(&self) -> PathBuf {
            panic!("not here")
        }
        fn installer(&self) -> Option<&dyn Installer> {
            Some(self)
        }
    }
    impl Installer for Pc {
        fn external(&self, _: &str) -> Option<bool> {
            Some(true)
        }
        fn dism(&self) -> PathBuf {
            self.t.0.join("dism.cmd")
        }
        fn format(&self, _: &str, _: u64, _: &str) -> Result<(), Fail> {
            *self.formatted.lock().unwrap() = true;
            Ok(())
        }
        fn attach(&self, _: &Path) -> Result<Box<dyn Attached>, Fail> {
            panic!("the file is not a disc")
        }
        fn root_of(&self, letter: &str) -> Option<String> {
            self.letters().iter().find(|l| l.0 == letter).map(|l| self.folder(l.1))
        }
        fn flush(&self, v: &Volume) -> Result<(), Fail> {
            if self.no_flush {
                return Err(Fail::new("io", "Windows can't write the last files to the disk."));
            }
            assert!(!self.said("bcdboot.txt").is_empty());
            self.flushed.lock().unwrap().push(Path::new(&v.root).file_name().unwrap().to_string_lossy().into_owned());
            Ok(())
        }
        fn patience(&self) -> Duration {
            Duration::from_millis(300)
        }
    }
    impl Host for Pc {
        fn vars(&self) -> Result<Box<dyn Vars>, Fail> {
            panic!("this operation reads no variable")
        }
        fn partitions(&self, _: &[u8; 16]) -> Result<Vec<Place>, Fail> {
            panic!("not here")
        }
        fn windows(&self) -> Option<&dyn WinHost> {
            Some(self)
        }
    }
    impl Sys for Pc {
        fn facts(&self, path: &str) -> Result<Facts, Fail> {
            self.disks.facts(path)
        }
        fn open(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
            self.disks.open(path, sector)
        }
        fn open_write(&self, path: &str, sector: u32) -> Result<Box<dyn WriteDev>, Fail> {
            self.disks.open_write(path, sector)
        }
        fn open_volume(&self, path: &str, sector: u32) -> Result<Arc<dyn Dev>, Fail> {
            self.disks.open_volume(path, sector)
        }
        fn same(&self, a: &str, b: &str) -> bool {
            a == b
        }
        fn holds(&self, file: &str, disk: &str) -> Vec<(u64, u64)> {
            self.disks.holds(file, disk)
        }
        fn lock_source(&self, p: &str, m: &Mount) -> Result<Box<dyn Any + Send + Sync>, Fail> {
            self.disks.lock_source(p, m)
        }
        fn random(&self, b: &mut [u8]) -> Result<(), Fail> {
            self.disks.random(b)
        }
        fn pc_start(&self) -> Option<&dyn Host> {
            Some(self)
        }
    }

    /// dism works for many minutes. By then another stick has the letter that the EFI partition had, and bcdboot wrote its files there.
    #[test]
    fn the_letter_of_the_start_partition_goes_to_another_drive() {
        let p = Pc::new(&[("S:", "other"), ("T:", "efi"), ("W:", "main")]);
        let last = p.apply(&Default::default());
        assert_eq!(p.said("bcdboot.txt"), ["W:\\Windows /s T: /f UEFI /nofirmwaresync"], "{last}");
        assert_eq!(last["event"], "done", "{last}");
    }

    /// The same for the partition of Windows: dism changed the Windows on another drive.
    #[test]
    fn the_letter_of_windows_goes_to_another_drive() {
        let p = Pc::new(&[("S:", "efi"), ("T:", "main"), ("W:", "other")]);
        let last = p.apply(&Default::default());
        assert!(last["event"] == "error" && last["code"] == "identity", "{last}");
        assert!(p.said("dism.txt").len() == 1 && p.said("bcdboot.txt").is_empty(), "{:?}", p.said("dism.txt"));
    }

    /// dism has the registry of the new Windows open in this Windows. A killed dism leaves it open.
    #[test]
    fn a_stop_waits_for_the_settings() {
        let p = Pc::new(&[]);
        p.tool("dism", "mkdir \"%~dp0main\\Windows\\System32\" 2>nul\r\nif not exist \"%~dp0main\\san_policy.xml\" exit /b 0\r\necho x>\"%~dp0begin\"\r\nping -n 4 127.0.0.1 >nul\r\necho x>\"%~dp0end\"");
        let control = Arc::new(Control::default());
        let (stop, seen) = (control.clone(), p.t.0.join("begin"));
        let t = std::thread::spawn(move || {
            for _ in 0..600 {
                if seen.exists() {
                    break;
                }
                std::thread::sleep(Duration::from_millis(50));
            }
            stop.stop.store(true, Ordering::Relaxed);
        });
        let last = p.apply(&control);
        t.join().unwrap();
        assert!(last["event"] == "stopped" && p.said("bcdboot.txt").is_empty(), "{last}");
        assert!(p.t.0.join("end").exists(), "the program was killed");
    }

    /// The user takes the disk out at "done". The last files must be on it.
    #[test]
    fn the_end_waits_for_the_last_files() {
        let p = Pc::new(&[]);
        assert_eq!(p.apply(&Default::default())["event"], "done");
        let mut f = p.flushed.lock().unwrap().clone();
        f.sort();
        assert_eq!(f, ["efi", "main"]);
        let mut p = Pc::new(&[]);
        p.no_flush = true;
        let last = p.apply(&Default::default());
        assert!(last["event"] == "error" && last["code"] == "io", "{last}");
    }

    /// The size of an edition is a text in the file. The sum with a large one was small, so the disk lost its files before the error.
    #[test]
    fn a_wrong_size_of_an_edition() {
        let wide = |s: &str| s.encode_utf16().flat_map(u16::to_le_bytes).collect::<Vec<u8>>();
        for (size, id) in [("16769767339735956014", "size"), ("18446744073709551615", "size"), ("00000000000000000000", "edition")] {
            let p = Pc::new(&[]);
            let mut w = windows_wim(1);
            let (from, to) = (wide(EDITION_SIZE), wide(size));
            while let Some(at) = w.windows(from.len()).position(|x| x == from) {
                w[at..at + to.len()].copy_from_slice(&to);
            }
            p.t.write("w.wim", &w);
            let plan = p.run(&p.request(), &Default::default());
            assert!(plan["can_apply"] == false && plan["checks"].as_array().unwrap().iter().any(|c| c["id"] == id && c["status"] == "fail"), "{size} {plan}");
        }
    }
}
