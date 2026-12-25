//! A folder with a chain of images and the disk of each time, for the tests of the chains.
#![allow(dead_code)]
use serde_json::{json, Value};

use crate::common;
use crate::image_common::*;

pub const MIB: usize = 1 << 20;

/// A disk with an MBR, two partitions and random content.
pub fn start_disk(seed: u64, mib: usize) -> Vec<u8> {
    let mut d = vec![0; MIB];
    d.extend(content(seed, (mib - 1) * MIB));
    d[440..444].copy_from_slice(&0x1234_5678u32.to_le_bytes());
    let half = (mib as u32 - 1) / 2 * 2048;
    common::parts::mbr_entry(&mut d, 446, 0, 0x83, 2048, half);
    common::parts::mbr_entry(&mut d, 462, 0, 0x83, 2048 + half, half);
    d[510..512].copy_from_slice(&[0x55, 0xAA]);
    d
}

/// Random changes after the first MiB: new bytes, zeros, and old bytes at another place.
pub fn change(rng: &mut Rng, d: &mut [u8]) {
    for _ in 0..1 + rng.below(5) {
        let n = 1 + rng.below(300_000) as usize;
        let at = MIB + rng.below((d.len() - MIB - n) as u64) as usize;
        match rng.below(4) {
            0 => d[at..at + n].fill(0),
            1 => {
                let from = MIB + rng.below((d.len() - MIB - n) as u64) as usize;
                d.copy_within(from..from + n, at);
            }
            2 => d[at] ^= 1,
            _ => d[at..at + n].iter_mut().for_each(|b| *b = rng.next() as u8),
        }
    }
}

pub struct Chain {
    pub t: Tmp,
    pub password: Option<&'static str>,
    /// (file name, the disk at that time).
    pub made: Vec<(String, Vec<u8>)>,
    pub disk: Vec<u8>,
}

impl Chain {
    pub fn new(seed: u64, mib: usize, password: Option<&'static str>) -> Chain {
        Chain { t: Tmp::new(), password, made: Vec::new(), disk: start_disk(seed, mib) }
    }
    pub fn image(&self, name: &str) -> Value {
        json!({"path": self.t.path(name), "password": self.password})
    }
    pub fn args(&self, name: &str, base: Option<&str>, part: u64) -> Value {
        let raw = self.t.write("disk.bin", &self.disk);
        let mut a = json!({"source": disk(&raw, 512), "target": {"path": self.t.path(name), "password": self.password, "part_size": part, "level": 1}, "mode": "all"});
        if let Some(b) = base {
            a["base"] = json!(self.t.path(b));
        }
        a
    }
    pub fn make(&mut self, name: &str, base: Option<&str>, part: u64) -> Value {
        let a = ask("image_make", self.args(name, base, part));
        self.made.push((name.into(), self.disk.clone()));
        a.done().clone()
    }
    pub fn good(&self, name: &str, want: &[u8]) {
        assert!(read_image(&self.t.path(name), self.password) == want, "{name} gives other bytes");
    }
    pub fn all_good(&self) {
        for (name, want) in &self.made {
            self.good(name, want);
        }
    }
}

/// A full image and `n` incremental ones, each with random changes.
pub fn chain(seed: u64, n: usize, mib: usize, password: Option<&'static str>) -> Chain {
    let mut c = Chain::new(seed, mib, password);
    let mut rng = Rng(seed * 77 + 5);
    c.make("g0.cqimg", None, 0);
    for i in 1..=n {
        change(&mut rng, &mut c.disk);
        let done = c.make(&format!("g{i}.cqimg"), Some(&format!("g{}.cqimg", i - 1)), 0);
        assert_eq!(done["parent"], format!("g{}.cqimg", i - 1));
        assert!(done["unchanged"].as_u64().unwrap() > 0);
    }
    c
}

/// Sets bytes of the header and makes its checksum right again.
pub fn forge(path: &str, f: impl Fn(&mut [u8])) {
    let mut d = std::fs::read(path).unwrap();
    f(&mut d);
    let crc = conqueror_disk::table::crc32(&d[..4092]);
    d[4092..4096].copy_from_slice(&crc.to_le_bytes());
    std::fs::write(path, d).unwrap();
}

/// The name and the bytes of each file of the folder.
pub fn files_of(t: &Tmp) -> Vec<(String, Vec<u8>)> {
    t.names().into_iter().map(|n| (n.clone(), std::fs::read(t.path(&n)).unwrap())).collect()
}
