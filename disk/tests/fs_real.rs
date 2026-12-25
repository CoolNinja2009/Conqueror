//! The readers on real images from tools/linux/make_disk_images.sh. The variable CONQUEROR_DISK_IMAGES names their folder.
//! Each image `<name>.img` has `<name>.manifest` with one line for each file: SHA-256, size and path, with tabs between them.

use std::collections::BTreeMap;
use std::sync::Arc;

use conqueror_disk::dev::{Dev, FileDev};
use conqueror_disk::fs::{self, Walk};

#[test]
fn real_images() {
    let Some(folder) = std::env::var_os("CONQUEROR_DISK_IMAGES") else {
        println!("CONQUEROR_DISK_IMAGES is not set: no real images to read.");
        return;
    };
    let mut count = 0;
    for entry in std::fs::read_dir(folder).expect("the folder of the images") {
        let image = entry.expect("an image").path();
        if image.extension().is_none_or(|e| e != "img") {
            continue;
        }
        one(&image);
        count += 1;
    }
    assert!(count > 0, "the folder has no images");
}

fn one(image: &std::path::Path) {
    let name = image.display();
    let manifest = std::fs::read_to_string(image.with_extension("manifest")).expect("the manifest");
    let want: BTreeMap<String, (u64, String)> = manifest
        .lines()
        .filter_map(|l| {
            let mut f = l.splitn(3, '\t');
            let (hash, size, path) = (f.next()?, f.next()?, f.next()?);
            Some((path.to_string(), (size.parse().ok()?, hash.to_string())))
        })
        .collect();
    let dev: Arc<dyn Dev> = Arc::new(FileDev::open(image.to_str().unwrap(), 512).expect("open the image"));
    let system = fs::open(dev).unwrap_or_else(|e| panic!("{name}: {}", e.text));
    let mut files = Vec::new();
    system
        .walk(Walk { deleted: false, system: false }, &mut |_, _| Ok(()), &mut |e| {
            // named streams of NTFS are not in the manifest
            if !e.folder && !e.path.rsplit('/').next().unwrap_or_default().contains(':') {
                files.push(e);
            }
            Ok(())
        })
        .unwrap_or_else(|e| panic!("{name}: {}", e.text));
    let mut found = BTreeMap::new();
    for e in files {
        let mut hash = Sha256::new();
        let mut buf = vec![0; 1 << 16];
        let mut at = 0;
        loop {
            let n = system.read_file(&e, at, &mut buf).unwrap_or_else(|f| panic!("{name}: {}: {}", e.path, f.text));
            if n == 0 {
                break;
            }
            hash.update(&buf[..n]);
            at += n as u64;
        }
        found.insert(e.path.clone(), (e.size, hash.finish()));
    }
    assert_eq!(found.keys().collect::<Vec<_>>(), want.keys().collect::<Vec<_>>(), "{name}: paths");
    for (path, value) in &want {
        assert_eq!(&found[path], value, "{name}: {path}");
    }
    // the bitmap must read
    system.used(&mut |_, _| Ok(())).unwrap_or_else(|e| panic!("{name}: {}", e.text));
    println!("{name}: {} files are correct", want.len());
}

struct Sha256 {
    h: [u32; 8],
    block: Vec<u8>,
    length: u64,
}
impl Sha256 {
    fn new() -> Sha256 {
        let h = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
        Sha256 { h, block: Vec::new(), length: 0 }
    }
    fn update(&mut self, data: &[u8]) {
        self.length += data.len() as u64;
        self.block.extend_from_slice(data);
        let whole = self.block.len() / 64 * 64;
        let rest = self.block.split_off(whole);
        for b in std::mem::replace(&mut self.block, rest).chunks(64) {
            self.round(b);
        }
    }
    fn round(&mut self, b: &[u8]) {
        const K: [u32; 64] = [
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        ];
        let mut w = [0u32; 64];
        for i in 0..64 {
            w[i] = if i < 16 {
                u32::from_be_bytes([b[i * 4], b[i * 4 + 1], b[i * 4 + 2], b[i * 4 + 3]])
            } else {
                let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
                let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
                w[i - 16].wrapping_add(s0).wrapping_add(w[i - 7]).wrapping_add(s1)
            };
        }
        let mut v = self.h;
        for i in 0..64 {
            let [a, b, c, d, e, f, g, h] = v;
            let t1 = h
                .wrapping_add(e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25))
                .wrapping_add((e & f) ^ (!e & g))
                .wrapping_add(K[i])
                .wrapping_add(w[i]);
            let t2 = (a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22)).wrapping_add((a & b) ^ (a & c) ^ (b & c));
            v = [t1.wrapping_add(t2), a, b, c, d.wrapping_add(t1), e, f, g];
        }
        for (h, v) in self.h.iter_mut().zip(v) {
            *h = h.wrapping_add(v);
        }
    }
    fn finish(mut self) -> String {
        let bits = self.length * 8;
        let pad = 1 + (119 - (self.length % 64) as usize) % 64;
        let mut tail = vec![0u8; pad];
        tail[0] = 0x80;
        tail.extend_from_slice(&bits.to_be_bytes());
        self.update(&tail);
        self.h.iter().map(|v| format!("{v:08x}")).collect()
    }
}

#[test]
fn sha256_is_correct() {
    let mut h = Sha256::new();
    h.update(b"abc");
    assert_eq!(h.finish(), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}
