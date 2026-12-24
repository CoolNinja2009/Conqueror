//! The logs of a SYSTEM hive (SYSTEM.LOG1, SYSTEM.LOG2). The copy of a Windows that runs is usually dirty: its last changes are in the
//! logs. Windows replays them on a copy of the three files in a private folder, and never on the volume of that Windows.
use std::path::Path;

use crate::hive::{self, Hive};
use crate::job::Fail;

pub const LOGS: [&str; 2] = ["SYSTEM.LOG1", "SYSTEM.LOG2"];

fn number(d: &[u8], at: usize) -> Option<u32> {
    d.get(at..at + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

/// The highest sequence number of the entries of a log.
pub fn last_entry(log: &[u8]) -> Option<u32> {
    let (mut at, mut last) = (512usize, None);
    while log.get(at..at + 4) == Some(b"HvLE") {
        let (Some(size), Some(seq)) = (number(log, at + 4), number(log, at + 12)) else { break };
        if size < 512 || size % 512 != 0 {
            break;
        }
        last = last.max(Some(seq));
        at = at.saturating_add(size as usize);
    }
    last
}

/// `Select\Current` of a hive that can be dirty: the header of a copy in memory is made clean for this read.
fn current(hive: &[u8]) -> Option<u32> {
    let mut d = hive.to_vec();
    if d.len() < 4096 {
        return None;
    }
    d.copy_within(4..8, 8);
    let sum = hive::checksum(&d).to_le_bytes();
    d[508..512].copy_from_slice(&sum);
    let h = Hive::open(d).ok()?;
    let select = h.open_key("Select").ok()??;
    h.dword(select, "Current").ok()?
}

/// Gives a changed hive a sequence number above all entries of the old logs, so that they can never apply to it.
pub fn pass(hive: &mut [u8], above: u32) {
    let next = number(hive, 4).unwrap_or(0).max(above).wrapping_add(1).to_le_bytes();
    hive[4..8].copy_from_slice(&next);
    hive[8..12].copy_from_slice(&next);
    let sum = hive::checksum(hive).to_le_bytes();
    hive[508..512].copy_from_slice(&sum);
}

/// The hive with the changes of its logs. `work`: the job folder of the helper. None: the hive needs no replay.
pub fn replayed(hive: &[u8], logs: &[Option<Vec<u8>>; 2], work: Option<&str>) -> Result<Option<Vec<u8>>, Fail> {
    let dirty = matches!(Hive::open(hive.to_vec()), Err(hive::Error::Dirty));
    let clean_at = number(hive, 8).unwrap_or(0);
    let newest = logs.iter().flatten().filter_map(|l| last_entry(l)).max();
    if !dirty && newest.is_none_or(|n| n <= clean_at) {
        return Ok(None);
    }
    let no = |why: &str| Fail::new("dirty", format!("Windows didn't close the registry file correctly, and {why}."));
    if newest.is_none_or(|n| n < clean_at) {
        return Err(no("its log files don't have the last changes"));
    }
    let Some(work) = work else { return Err(no("this system can't read its log files")) };
    let before = current(hive).ok_or_else(|| no("Conqueror can't read it"))?;
    let out = load(hive, logs, Path::new(work))?;
    let good = Hive::open(out.clone()).ok().is_some() && current(&out) == Some(before);
    if !good {
        return Err(no("the log files don't repair it"));
    }
    Ok(Some(out))
}

#[cfg(not(windows))]
fn load(_: &[u8], _: &[Option<Vec<u8>>; 2], _: &Path) -> Result<Vec<u8>, Fail> {
    Err(Fail::new("dirty", "Only Windows can read the log files of the registry. Do this in Windows."))
}

/// Copies the files into a new folder for administrators only, and lets Windows load and unload the copy.
#[cfg(windows)]
fn load(hive: &[u8], logs: &[Option<Vec<u8>>; 2], work: &Path) -> Result<Vec<u8>, Fail> {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Foundation::LocalFree;
    use windows_sys::Win32::Security::Authorization::ConvertStringSecurityDescriptorToSecurityDescriptorW;
    use windows_sys::Win32::Security::SECURITY_ATTRIBUTES;
    use windows_sys::Win32::Storage::FileSystem::CreateDirectoryW;
    use windows_sys::Win32::System::Registry::{RegCloseKey, RegFlushKey, RegLoadAppKeyW, KEY_ALL_ACCESS};

    struct Private(std::path::PathBuf);
    impl Drop for Private {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }
    let w = |s: &std::ffi::OsStr| s.encode_wide().chain([0]).collect::<Vec<u16>>();
    let mut random = [0u8; 8];
    getrandom::fill(&mut random).map_err(|e| Fail::new("engine", format!("Windows gave no random number: {e}")))?;
    let folder = work.join(format!("newpc-{:016x}", u64::from_le_bytes(random)));
    // SYSTEM, the administrators and the owner: a SYSTEM hive holds secrets of its Windows
    let sddl = w("D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;OW)".as_ref());
    let mut sd = std::ptr::null_mut();
    // SAFETY: the text ends with 0, and the call fills the pointer.
    if unsafe { ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.as_ptr(), 1, &mut sd, std::ptr::null_mut()) } == 0 {
        return Err(std::io::Error::last_os_error().into());
    }
    let sa = SECURITY_ATTRIBUTES { nLength: size_of::<SECURITY_ATTRIBUTES>() as u32, lpSecurityDescriptor: sd, bInheritHandle: 0 };
    // SAFETY: the path ends with 0, and the descriptor lives until after the call.
    let made = unsafe { CreateDirectoryW(w(folder.as_os_str()).as_ptr(), &sa) };
    let error = std::io::Error::last_os_error();
    // SAFETY: the call above allocated it.
    unsafe { LocalFree(sd) };
    if made == 0 {
        return Err(Fail::new("io", format!("Conqueror can't make a folder for the copy of the registry: {error}")));
    }
    let folder = Private(folder);
    let file = folder.0.join("SYSTEM");
    std::fs::write(&file, hive)?;
    for (name, log) in LOGS.iter().zip(logs) {
        if let Some(log) = log {
            std::fs::write(folder.0.join(name), log)?;
        }
    }
    let mut key = std::ptr::null_mut();
    // SAFETY: the path ends with 0, and the call fills the handle.
    let e = unsafe { RegLoadAppKeyW(w(file.as_os_str()).as_ptr(), &mut key, KEY_ALL_ACCESS, 0, 0) };
    if e != 0 {
        return Err(Fail::new("dirty", format!("Windows can't repair the copy of the registry from its log files (error {e}).")));
    }
    // SAFETY: the handle is open. The hive unloads when its last handle closes.
    let flushed = unsafe { RegFlushKey(key) };
    // SAFETY: as above.
    unsafe { RegCloseKey(key) };
    if flushed != 0 {
        return Err(Fail::new("dirty", format!("Windows can't save the copy of the registry (error {flushed}).")));
    }
    Ok(std::fs::read(&file)?)
}
