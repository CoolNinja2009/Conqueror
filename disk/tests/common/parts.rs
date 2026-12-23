//! Disks with an MBR or a GPT.
use super::{p16, p32, p64, put, utf16};
use conqueror_disk::table::crc32;

pub const BASIC: [u8; 16] = [0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7];

pub fn mbr_entry(b: &mut [u8], at: usize, boot: u8, kind: u8, first: u32, sectors: u32) {
    b[at] = boot;
    b[at + 4] = kind;
    p32(b, at + 8, first);
    p32(b, at + 12, sectors);
}

/// A disk of `sectors` sectors: a primary partition and an extended one with two logical partitions.
pub fn mbr(sectors: usize, sector: usize) -> Vec<u8> {
    let mut d = vec![0; sectors * sector];
    p32(&mut d, 440, 0x1A2B_3C4D);
    mbr_entry(&mut d, 446, 0x80, 0x07, 64, 100);
    mbr_entry(&mut d, 462, 0, 0x0F, 200, 300);
    p16(&mut d, 510, 0xAA55);
    // EBR 1 at 200: partition at +2, next EBR at 200 + 100
    let e = 200 * sector;
    mbr_entry(&mut d[e..], 446, 0, 0x83, 2, 50);
    mbr_entry(&mut d[e..], 462, 0, 0x05, 100, 60);
    p16(&mut d, e + 510, 0xAA55);
    let e = 300 * sector;
    mbr_entry(&mut d[e..], 446, 0, 0x82, 2, 40);
    p16(&mut d, e + 510, 0xAA55);
    d
}

/// A GPT disk with partitions (first, last) and names.
pub fn gpt(sectors: usize, sector: usize, parts: &[(u64, u64, &str)]) -> Vec<u8> {
    let mut d = vec![0; sectors * sector];
    mbr_entry(&mut d, 446, 0, 0xEE, 1, (sectors - 1) as u32);
    p16(&mut d, 510, 0xAA55);
    let mut entries = vec![0u8; 128 * 128];
    for (i, (first, last, name)) in parts.iter().enumerate() {
        let e = &mut entries[i * 128..(i + 1) * 128];
        put(e, 0, &BASIC);
        put(e, 16, &[i as u8 + 1; 16]);
        p64(e, 32, *first);
        p64(e, 40, *last);
        put(e, 56, &utf16(name));
    }
    let list = entries.len().div_ceil(sector);
    let last = (sectors - 1) as u64;
    for (my, other, at) in [(1, last, 2), (last, 1, last - list as u64)] {
        let mut h = vec![0u8; 92];
        put(&mut h, 0, b"EFI PART");
        p32(&mut h, 8, 0x10000);
        p32(&mut h, 12, 92);
        p64(&mut h, 24, my);
        p64(&mut h, 32, other);
        p64(&mut h, 40, 2 + list as u64);
        p64(&mut h, 48, last - list as u64 - 1);
        put(&mut h, 56, &[9; 16]);
        p64(&mut h, 72, at);
        p32(&mut h, 80, 128);
        p32(&mut h, 84, 128);
        p32(&mut h, 88, crc32(&entries));
        let crc = crc32(&h);
        p32(&mut h, 16, crc);
        put(&mut d, my as usize * sector, &h);
        put(&mut d, at as usize * sector, &entries);
    }
    d
}
