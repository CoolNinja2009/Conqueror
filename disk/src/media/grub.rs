//! What a GRUB for UEFI has in its file: where it reads its configuration, and its commands. Pure functions over bytes.
//!
//! A core image of GRUB has a section `mods` with a header (`mimg`) and a list of objects: modules (ELF files), a small file system, a first
//! configuration and the prefix, which is the folder of `grub.cfg`. A signed GRUB can't load more modules, so its commands are these ones.
//! The form follows `include/grub/kernel.h` of GRUB 2.12, and was compared with the signed GRUB of Debian 13.
use crate::fs::{u16le, u32le, u64le};

/// The machines that a stick with a menu can start: (machine of a PE file, name of the first file, name of GRUB, name of the key manager, name in GRUB).
pub const ARCHS: [(u16, &str, &str, &str, &str); 2] = [(0x8664, "bootx64.efi", "grubx64.efi", "mmx64.efi", "x86_64"), (0xAA64, "bootaa64.efi", "grubaa64.efi", "mmaa64.efi", "arm64")];

/// The modules that the menu needs.
const NEEDS: [&str; 7] = ["normal", "part_gpt", "fat", "search", "search_fs_uuid", "chain", "test"];

const ELF: u32 = 0;
const CONFIG: u32 = 2;
const PREFIX: u32 = 3;

#[derive(Debug, Default, Clone, PartialEq)]
pub struct Core {
    /// The folder of `grub.cfg` on the partition that GRUB came from.
    pub prefix: String,
    /// The configuration in the file itself.
    pub config: String,
    pub modules: Vec<String>,
}

/// The bytes of a section of a PE file, for this machine.
fn section<'a>(b: &'a [u8], machine: u16, name: &[u8]) -> Option<&'a [u8]> {
    let pe = u32le(b.get(..64).filter(|h| h.starts_with(b"MZ"))?, 60) as usize;
    let head = b.get(pe..pe.checked_add(24)?).filter(|h| h.starts_with(b"PE\0\0") && u16le(h, 4) == machine)?;
    let first = pe + 24 + u16le(head, 20) as usize;
    (0..usize::from(u16le(head, 6)).min(96)).find_map(|i| {
        let s = b.get(first + i * 40..first + i * 40 + 40)?;
        let own = s[..8].split(|c| *c == 0).next()?;
        let (size, at) = (u32le(s, 16).min(u32le(s, 8).max(1)) as usize, u32le(s, 20) as usize);
        (own == name).then(|| b.get(at..at.checked_add(size)?)).flatten()
    })
}

fn text(b: &[u8]) -> String {
    String::from_utf8_lossy(b.split(|c| *c == 0).next().unwrap_or_default()).into_owned()
}

/// The name in the section `.modname` of a module (ELF64).
fn module(b: &[u8]) -> Option<String> {
    b.get(..64).filter(|h| h.starts_with(b"\x7FELF\x02\x01"))?;
    let list = usize::try_from(u64le(b, 40)).ok()?;
    let (each, count, names) = (u16le(b, 58) as usize, u16le(b, 60) as usize, u16le(b, 62) as usize);
    let head = |i: usize| b.get(list.checked_add(i * each)?..)?.get(..64).filter(|_| each >= 64);
    let strings = usize::try_from(u64le(head(names)?, 24)).ok()?;
    // a count that the file does not have must not cost time: a file can have many modules
    (0..count).map_while(head).find_map(|h| {
        let own = b.get(strings.checked_add(u32le(h, 0) as usize)?..)?;
        let (at, size) = (usize::try_from(u64le(h, 24)).ok()?, usize::try_from(u64le(h, 32)).ok()?);
        own.starts_with(b".modname\0").then(|| b.get(at..at.checked_add(size)?)).flatten().map(text)
    })
}

/// The parts of a GRUB for a machine with 64 bits. None: this is no GRUB, or one of another form.
pub fn read(b: &[u8], machine: u16) -> Option<Core> {
    let m = section(b, machine, b"mods")?;
    m.get(..24).filter(|h| h.starts_with(b"mimg"))?;
    let (mut at, end) = (usize::try_from(u64le(m, 8)).ok()?, usize::try_from(u64le(m, 16)).ok()?);
    let m = m.get(..end)?;
    let mut core = Core::default();
    while at < end {
        let h = m.get(at..at.checked_add(8)?)?;
        let size = u32le(h, 4) as usize;
        let body = m.get(at + 8..at.checked_add(size)?)?;
        match u32le(h, 0) {
            ELF => core.modules.extend(module(body)),
            CONFIG => core.config = text(body),
            PREFIX => core.prefix = text(body),
            _ => {}
        }
        at += size.max(8);
    }
    Some(core)
}

impl Core {
    /// True when this GRUB can show the menu: its prefix is a plain folder on its own partition, the configuration in the file goes on to the
    /// one in the prefix, and it has each command that the menu needs.
    pub fn fits(&self) -> bool {
        let folder = |p: &str| !p.is_empty() && p != "." && p != ".." && p.len() <= 32 && p.bytes().all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c));
        let plain = self.prefix.strip_prefix('/').is_some_and(|p| p.split('/').count() <= 4 && p.split('/').all(folder));
        let goes_on = self.config.trim().is_empty() || self.config.contains("prefix") || self.config.contains("(memdisk)/grub.cfg");
        plain && goes_on && NEEDS.iter().all(|n| self.modules.iter().any(|m| m == n))
    }
}

/// The generation of a part (`shim`, `grub`) in the section `.sbat`. A PC can refuse a small one after an update. 0: not there.
pub fn generation(b: &[u8], machine: u16, part: &str) -> u32 {
    let t = section(b, machine, b".sbat").map(text).unwrap_or_default();
    t.lines().find_map(|l| l.strip_prefix(part)?.strip_prefix(',')?.split(',').next()?.trim().parse().ok()).unwrap_or(0)
}

/// True for a shim: a start file that starts the GRUB next to it.
pub fn is_shim(b: &[u8], machine: u16, grub: &str) -> bool {
    let name: Vec<u8> = grub.encode_utf16().flat_map(u16::to_le_bytes).collect();
    generation(b, machine, "shim") > 0 && b.windows(name.len()).any(|w| w.eq_ignore_ascii_case(&name))
}

/// True when the PE file has a place for signatures that is not empty.
pub fn has_signature(b: &[u8]) -> bool {
    let find = || {
        let pe = u32le(b.get(..64)?, 60) as usize;
        let first = pe + 24 + if u16le(b.get(pe + 24..pe + 26)?, 0) == 0x20B { 112 } else { 96 };
        let d = b.get(first + 32..first + 40)?;
        let (at, len) = (u32le(d, 0) as usize, u32le(d, 4) as usize);
        Some(at > 0 && len > 8 && at.checked_add(len)? <= b.len())
    };
    find().unwrap_or(false)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_real_grub() {
        // CONQUEROR_GRUB: the folder with BOOTX64.EFI and GRUBX64.EFI of a signed stick
        let Ok(folder) = std::env::var("CONQUEROR_GRUB") else { return };
        let (shim, grub) = (std::fs::read(format!("{folder}/BOOTX64.EFI")).unwrap(), std::fs::read(format!("{folder}/GRUBX64.EFI")).unwrap());
        let c = read(&grub, 0x8664).unwrap();
        println!("{} {:?} {} modules, shim {}, grub {}", c.prefix, c.config, c.modules.len(), generation(&shim, 0x8664, "shim"), generation(&grub, 0x8664, "grub"));
        assert!(c.fits() && is_shim(&shim, 0x8664, "grubx64.efi") && !is_shim(&grub, 0x8664, "grubx64.efi"));
        assert!(has_signature(&shim) && has_signature(&grub) && read(&shim, 0x8664).is_none() && read(&grub, 0xAA64).is_none());
    }

    #[test]
    fn damaged_files_give_nothing() {
        for n in [0, 1, 63, 64, 100, 400] {
            let mut b = vec![0xFF; n];
            assert!(read(&b, 0x8664).is_none() && !has_signature(&b) && generation(&b, 0x8664, "shim") == 0);
            if n > 1 {
                b[..2].copy_from_slice(b"MZ");
                assert!(read(&b, 0x8664).is_none() && !has_signature(&b) && !is_shim(&b, 0x8664, "grubx64.efi"));
            }
        }
        let c = |prefix: &str, config: &str| Core { prefix: prefix.into(), config: config.into(), modules: NEEDS.iter().map(|n| n.to_string()).collect() };
        assert!(c("/boot/grub", "").fits() && c("/EFI/debian", "normal (memdisk)/grub.cfg\n").fits());
        for bad in ["", "/", "boot", "(,gpt2)/boot/grub", "/a/../b", "/a b", "/a//b", "/a/b/c/d/e"] {
            assert!(!c(bad, "").fits(), "{bad}");
        }
        assert!(!c("/boot/grub", "search --file /x").fits());
        let mut less = c("/boot/grub", "");
        less.modules.retain(|m| m != "chain");
        assert!(!less.fits());
    }
}
