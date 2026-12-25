//! The start files of a clone with new IDs. Windows finds its partitions by their IDs: in the BCD store, and in the list of drive letters of
//! the registry. Linux finds them by IDs in fstab and in the files of its boot loader. A clone with new IDs gets the new values there.
//!
//! Each new value has the length of the old value, so the change stays inside the blocks of the file. The file system does not change.
//! A registry file has a checksum only for its first 512 bytes, and no value of this list is there.
use std::sync::Arc;

use super::dev::Fence;
use super::tables::hex;
use crate::dev::Dev;
use crate::fs::{self, u32le, u64le, Entry, Walk};
use crate::job::Fail;
use crate::table::guid_text;

/// A registry file of Windows is smaller than this.
const MOST: u64 = 256 << 20;

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum What {
    /// A registry file: the BCD store or the hive SYSTEM.
    Hive,
    Text,
}

/// The files that name a partition by its ID.
pub fn start_file(path: &str) -> Option<What> {
    let p = path.to_ascii_lowercase();
    match p.as_str() {
        "/efi/microsoft/boot/bcd" | "/efi/microsoft/recovery/bcd" | "/boot/bcd" | "/windows/system32/config/system" => return Some(What::Hive),
        "/etc/fstab" | "/etc/crypttab" | "/etc/default/grub" | "/etc/kernel/cmdline" | "/refind_linux.conf" | "/boot/refind_linux.conf" => return Some(What::Text),
        _ => {}
    }
    let (folder, name) = p.rsplit_once('/')?;
    let entry = name.ends_with(".conf") && (folder == "/loader/entries" || folder == "/boot/loader/entries" || folder == "/boot/efi/loader/entries");
    let grub = name == "grub.cfg" && (folder.starts_with("/boot/") || folder.starts_with("/grub") || folder.starts_with("/efi/"));
    (entry || grub).then_some(What::Text)
}

/// The old values and the new ones.
#[derive(Default, Debug, Clone)]
pub struct Swaps {
    /// GUIDs of the disk and of its partitions.
    guids: Vec<([u8; 16], [u8; 16])>,
    /// An MBR disk: the old and the new signature, and the old and the new place of each partition in bytes.
    signature: Option<(u32, u32)>,
    places: Vec<(u64, u64)>,
    texts: Vec<(Vec<u8>, Vec<u8>)>,
}
impl Swaps {
    pub fn guid(&mut self, old: [u8; 16], new: [u8; 16]) {
        if old != new && old != [0; 16] {
            self.guids.push((old, new));
            self.text(guid_text(&old), guid_text(&new));
        }
    }
    pub fn mbr(&mut self, signature: (u32, u32), places: Vec<(u64, u64)>) {
        if signature.0 != 0 && (signature.0 != signature.1 || places.iter().any(|p| p.0 != p.1)) {
            self.signature = Some(signature);
            self.places = places;
            if signature.0 != signature.1 {
                self.text(format!("{:08x}-", signature.0), format!("{:08x}-", signature.1));
            }
        }
    }
    /// The serial number of a volume, as `ids::serial` gives it: 8 bytes for NTFS, else 4.
    pub fn serial(&mut self, old: [u8; 8], new: [u8; 8], ntfs: bool) {
        let form = |s: [u8; 8]| match ntfs {
            true => format!("{:016X}", u64::from_le_bytes(s)),
            false => format!("{:02X}{:02X}-{:02X}{:02X}", s[3], s[2], s[1], s[0]),
        };
        self.text(form(old), form(new));
    }
    fn text(&mut self, old: String, new: String) {
        if old != new && old.len() == new.len() {
            self.texts.push((old.into_bytes(), new.into_bytes()));
        }
    }
    pub fn is_empty(&self) -> bool {
        self.guids.is_empty() && self.signature.is_none() && self.texts.is_empty()
    }

    /// The changes in the content of one file: (offset, new bytes).
    pub fn find(&self, what: What, data: &[u8]) -> Vec<(usize, Vec<u8>)> {
        let mut out = Vec::new();
        match what {
            What::Text => {
                for (old, new) in &self.texts {
                    for at in matches(data, old, true) {
                        // a GUID, a serial number or "signature-NN" that is not a part of a longer ID
                        let word = |i: Option<usize>| i.and_then(|i| data.get(i)).is_some_and(|c| c.is_ascii_alphanumeric() || *c == b'-');
                        let end = at + old.len() + if old.ends_with(b"-") { 2 } else { 0 };
                        if !word(at.checked_sub(1)) && !word(Some(end)) {
                            let small = data[at..at + old.len()].iter().any(u8::is_ascii_lowercase) || !data[at..at + old.len()].iter().any(u8::is_ascii_uppercase) && old.iter().any(u8::is_ascii_lowercase);
                            out.push((at, if small { new.to_ascii_lowercase() } else { new.to_ascii_uppercase() }));
                        }
                    }
                }
            }
            What::Hive => {
                for (old, new) in &self.guids {
                    out.extend(matches(data, old, false).into_iter().map(|at| (at, new.to_vec())));
                }
                if let Some((old, new)) = self.signature {
                    for at in matches(data, &old.to_le_bytes(), false) {
                        for (from, to) in &self.places {
                            // a device of the BCD store: the place of the partition, 8 zeros, 4 bytes, the style 1 (MBR), the signature
                            let bcd = at >= 24 && u64le(data, at - 24) == *from && u64le(data, at - 16) == 0 && u32le(data, at - 4) == 1;
                            // a drive letter: the signature, then the place
                            let letter = u64le(data, at + 4) == *from && data.len() >= at + 12;
                            if bcd {
                                out.push((at - 24, to.to_le_bytes().to_vec()));
                            }
                            if letter {
                                out.push((at + 4, to.to_le_bytes().to_vec()));
                            }
                            if bcd || letter {
                                out.push((at, new.to_le_bytes().to_vec()));
                                break;
                            }
                        }
                    }
                }
            }
        }
        out.sort();
        out.dedup();
        out
    }
}

fn matches(data: &[u8], want: &[u8], any_case: bool) -> Vec<usize> {
    let Some(first) = want.first() else { return Vec::new() };
    let same = |a: &[u8]| if any_case { a.eq_ignore_ascii_case(want) } else { a == want };
    (0..(data.len() + 1).saturating_sub(want.len())).filter(|i| (data[*i] == *first || any_case && data[*i].eq_ignore_ascii_case(first)) && same(&data[*i..*i + want.len()])).collect()
}

/// What a run did with the start files of one disk.
#[derive(Default, Debug, PartialEq)]
pub struct Done {
    /// The number of files with new values.
    pub files: u64,
    /// The names of the files that need new values and did not get them.
    pub left: Vec<String>,
}

/// Puts the new values into the files of one volume. `target` reads the disk, and `start` is the place of the volume on it.
pub fn correct(target: Arc<dyn Dev>, start: u64, length: u64, swaps: &Swaps, is: &dyn Fn(&str) -> Option<What>, fence: &Fence, done: &mut Done) -> Result<(), Fail> {
    let volume = fs::open(Arc::new(crate::dev::Window::new(target, start, length)))?;
    let mut list: Vec<(Entry, What)> = Vec::new();
    volume.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
        if let Some(what) = is(&e.path).filter(|_| !e.folder && !e.link && !e.other) {
            if list.len() < 1000 {
                list.push((e, what));
            }
        }
        Ok(())
    })?;
    for (e, what) in list {
        if e.size > MOST {
            done.left.push(e.path);
            continue;
        }
        let mut data = vec![0; e.size as usize];
        let mut at = 0;
        while at < data.len() {
            match volume.read_file(&e, at as u64, &mut data[at..])? {
                0 => break,
                n => at += n,
            }
        }
        let list = swaps.find(what, &data);
        if list.is_empty() {
            continue;
        }
        // the content must be on the disk as it is: not in the record of the file, not compressed and not encrypted
        let places: Option<Vec<_>> = list.iter().map(|(at, new)| places(&e, *at as u64, new)).collect();
        let Some(places) = places.filter(|_| !e.resident && !e.compressed && !e.encrypted) else {
            done.left.push(e.path);
            continue;
        };
        for (at, bytes) in places.iter().flatten() {
            put(fence, start + at, bytes)?;
        }
        done.files += 1;
    }
    Ok(())
}

/// The places of a range of a file in its partition. None: a part of it is not on the disk.
fn places(e: &Entry, mut at: u64, mut new: &[u8]) -> Option<Vec<(u64, Vec<u8>)>> {
    let mut out = Vec::new();
    if at.checked_add(new.len() as u64)? > e.valid.min(e.size) {
        return None;
    }
    while !new.is_empty() {
        let x = e.extents.iter().find(|x| x.file_offset <= at && at - x.file_offset < x.length && !x.unwritten)?;
        let n = new.len().min(usize::try_from(x.file_offset + x.length - at).unwrap_or(usize::MAX));
        out.push((x.offset?.checked_add(at - x.file_offset)?, new[..n].to_vec()));
        new = &new[n..];
        at += n as u64;
    }
    Some(out)
}

/// Changes some bytes of the target: reads the sectors around them, writes them and reads them again.
fn put(fence: &Fence, at: u64, bytes: &[u8]) -> Result<(), Fail> {
    let sector = u64::from(fence.sector());
    let first = at / sector * sector;
    let end = (at + bytes.len() as u64).div_ceil(sector) * sector;
    let mut b = fence.read(first, (end - first) as usize)?;
    b[(at - first) as usize..][..bytes.len()].copy_from_slice(bytes);
    fence.write(first, &b)?;
    if fence.read(first, b.len())?[..] != b[..] {
        return Err(Fail::new("verify", format!("The check failed: the target gives other data at {first} ({}).", hex(&bytes[..bytes.len().min(4)]))));
    }
    Ok(())
}
