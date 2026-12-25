//! The hashes of files, and reads that go past the cache.
use std::io::{self, Read};
use std::path::Path;

use sha2::Digest;

use crate::dev::Aligned;
use crate::sys::copy as sys;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Algo {
    Sha256,
    Sha1,
    Md5,
    Xxh64,
}

impl Algo {
    pub fn parse(s: &str) -> Option<Algo> {
        Some(match s {
            "sha256" => Algo::Sha256,
            "sha1" => Algo::Sha1,
            "md5" => Algo::Md5,
            "xxh64" => Algo::Xxh64,
            _ => return None,
        })
    }
    pub fn name(self) -> &'static str {
        match self {
            Algo::Sha256 => "sha256",
            Algo::Sha1 => "sha1",
            Algo::Md5 => "md5",
            Algo::Xxh64 => "xxh64",
        }
    }
    /// The length of the hash as text.
    pub fn length(self) -> usize {
        match self {
            Algo::Sha256 => 64,
            Algo::Sha1 => 40,
            Algo::Md5 => 32,
            Algo::Xxh64 => 16,
        }
    }
}

pub enum Hasher {
    Sha256(sha2::Sha256),
    Sha1(sha1::Sha1),
    Md5(md5::Md5),
    Xxh64(Box<xxhash_rust::xxh64::Xxh64>),
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

impl Hasher {
    pub fn new(a: Algo) -> Hasher {
        match a {
            Algo::Sha256 => Hasher::Sha256(Default::default()),
            Algo::Sha1 => Hasher::Sha1(Default::default()),
            Algo::Md5 => Hasher::Md5(Default::default()),
            Algo::Xxh64 => Hasher::Xxh64(Box::new(xxhash_rust::xxh64::Xxh64::new(0))),
        }
    }
    pub fn update(&mut self, b: &[u8]) {
        match self {
            Hasher::Sha256(h) => h.update(b),
            Hasher::Sha1(h) => h.update(b),
            Hasher::Md5(h) => h.update(b),
            Hasher::Xxh64(h) => h.update(b),
        }
    }
    pub fn done(self) -> String {
        match self {
            Hasher::Sha256(h) => hex(&h.finalize()),
            Hasher::Sha1(h) => hex(&h.finalize()),
            Hasher::Md5(h) => hex(&h.finalize()),
            Hasher::Xxh64(h) => format!("{:016x}", h.digest()),
        }
    }
}

/// Why a hash has no result.
pub enum Stop<E> {
    Read(io::Error),
    Told(E),
}

/// The hash of a file from the disk, not from the cache. `tick` gets the count of each block, and can end the work.
/// The second value is false when the system could not read past the cache.
pub fn of_disk<E>(path: &Path, algo: Algo, mut tick: impl FnMut(u64) -> Result<(), E>) -> Result<(String, bool), Stop<E>> {
    let (mut file, uncached) = sys::open_uncached(path).map_err(Stop::Read)?;
    let mut buf = Aligned::new(1 << 20);
    let mut h = Hasher::new(algo);
    loop {
        let n = match file.read(&mut buf) {
            Ok(n) => n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(Stop::Read(e)),
        };
        if n == 0 {
            return Ok((h.done(), uncached));
        }
        h.update(&buf[..n]);
        tick(n as u64).map_err(Stop::Told)?;
    }
}

/// The hash of a source file.
pub fn of_source<E>(path: &Path, algo: Algo, mut tick: impl FnMut(u64) -> Result<(), E>) -> Result<String, Stop<E>> {
    let mut file = sys::open_read(path).map_err(Stop::Read)?;
    let mut buf = vec![0u8; 1 << 20];
    let mut h = Hasher::new(algo);
    loop {
        let n = match file.read(&mut buf) {
            Ok(n) => n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(Stop::Read(e)),
        };
        if n == 0 {
            return Ok(h.done());
        }
        h.update(&buf[..n]);
        tick(n as u64).map_err(Stop::Told)?;
    }
}

/// Two files have the same bytes.
pub fn same_content(a: &Path, b: &Path) -> bool {
    let go = || -> Result<bool, Stop<()>> {
        let ha = of_source(a, Algo::Sha256, |_| Ok(()))?;
        Ok(ha == of_source(b, Algo::Sha256, |_| Ok(()))?)
    };
    go().unwrap_or(false)
}
