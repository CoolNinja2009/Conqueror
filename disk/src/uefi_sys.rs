//! The start variables of the systems: the firmware calls of Windows and the files of efivarfs on Linux. Only the writer (feature
//! `write`) has the code that writes them, so ConquerorDisk cannot. NO TEST WRITES A REAL VARIABLE: the tests use `uefi::Fake` and a
//! temporary folder in the place of efivarfs.
use std::io::{self, Read};
use std::path::PathBuf;
#[cfg(feature = "write")]
use std::path::Path;

use serde_json::{json, Value};

use crate::job::{Fail, Job};
use crate::uefi::{Snapshot, Var, Vars};
#[cfg(windows)]
use crate::uefi::boot_name;

/// The GUID of the global variables.
pub const GLOBAL: &str = "8be4df61-93ca-11d2-aa0d-00e098032b8c";

/// The variables of this PC.
pub fn system() -> Result<Box<dyn Vars>, Fail> {
    #[cfg(windows)]
    return Ok(Box::new(Firmware::open()));
    #[cfg(target_os = "linux")]
    return Ok(Box::new(Efivarfs { dir: "/sys/firmware/efi/efivars".into(), uefi: std::path::Path::new("/sys/firmware/efi").is_dir() }));
    #[allow(unreachable_code)]
    Err(Fail::unsupported("Conqueror can't read the start entries on this system."))
}

/// The operation `start_entries` of ConquerorDisk.
pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    report(&*system()?, job)
}

pub fn report(vars: &dyn Vars, job: &Job) -> Result<Value, Fail> {
    if !vars.uefi() {
        return Ok(json!({"uefi": false, "timeout": null}));
    }
    let s = Snapshot::read(vars)?;
    for row in s.rows() {
        job.alive()?;
        job.row(row);
    }
    Ok(json!({"uefi": true, "timeout": s.timeout()}))
}

/// efivarfs: one file for each variable, with 4 bytes of attributes before the data.
pub struct Efivarfs {
    pub dir: PathBuf,
    pub uefi: bool,
}

impl Efivarfs {
    fn path(&self, name: &str) -> PathBuf {
        self.dir.join(format!("{name}-{GLOBAL}"))
    }
}

impl Vars for Efivarfs {
    fn uefi(&self) -> bool {
        self.uefi
    }
    fn list(&self) -> Result<Vec<String>, Fail> {
        let tail = format!("-{GLOBAL}");
        let mut names = Vec::new();
        for entry in std::fs::read_dir(&self.dir)? {
            if let Some(name) = entry?.file_name().to_str().and_then(|n| n.strip_suffix(&tail)) {
                names.push(name.to_string());
            }
        }
        Ok(names)
    }
    fn get(&self, name: &str) -> Result<Option<Var>, Fail> {
        let mut file = match std::fs::File::open(self.path(name)) {
            Ok(f) => f,
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e.into()),
        };
        let mut b = Vec::new();
        file.by_ref().take(1 << 16).read_to_end(&mut b)?;
        // a variable that was removed just now gives an empty file
        if b.len() < 4 {
            return Ok(None);
        }
        Ok(Some(Var { attributes: u32::from_le_bytes([b[0], b[1], b[2], b[3]]), data: b.split_off(4) }))
    }
    #[cfg(feature = "write")]
    fn set(&self, name: &str, var: Option<&Var>) -> Result<(), Fail> {
        write_file(&self.path(name), var).map_err(Fail::from)
    }
}

/// The kernel makes a variable file immutable, so that a wrong `rm` cannot remove it.
#[cfg(all(feature = "write", target_os = "linux"))]
fn immutable(path: &Path, on: bool) -> bool {
    use std::os::fd::AsRawFd;
    const IMMUTABLE: libc::c_long = 0x10;
    let Ok(f) = std::fs::File::open(path) else { return false };
    let mut flags: libc::c_long = 0;
    // SAFETY: the file is open and the call writes one long.
    if unsafe { libc::ioctl(f.as_raw_fd(), libc::FS_IOC_GETFLAGS as _, &mut flags) } != 0 {
        return false;
    }
    let was = flags & IMMUTABLE != 0;
    flags = if on { flags | IMMUTABLE } else { flags & !IMMUTABLE };
    // SAFETY: as above, the call reads one long.
    let _ = unsafe { libc::ioctl(f.as_raw_fd(), libc::FS_IOC_SETFLAGS as _, &flags) };
    was
}
#[cfg(all(feature = "write", not(target_os = "linux")))]
fn immutable(_: &Path, _: bool) -> bool {
    false
}

#[cfg(feature = "write")]
fn write_file(path: &Path, var: Option<&Var>) -> io::Result<()> {
    use std::io::Write;
    let was = immutable(path, false);
    let done = match var {
        None => match std::fs::remove_file(path) {
            Err(e) if e.kind() != io::ErrorKind::NotFound => Err(e),
            _ => return Ok(()),
        },
        Some(v) => {
            let mut b = v.attributes.to_le_bytes().to_vec();
            b.extend_from_slice(&v.data);
            let mut o = std::fs::OpenOptions::new();
            // no truncate: efivarfs takes one write as the new value
            o.write(true).create(true).truncate(false);
            #[cfg(unix)]
            std::os::unix::fs::OpenOptionsExt::mode(&mut o, 0o644);
            o.open(path).and_then(|mut f| {
                let n = f.write(&b)?;
                if n != b.len() {
                    return Err(io::ErrorKind::WriteZero.into());
                }
                // a usual file keeps the end of a longer old value
                if f.metadata()?.len() > n as u64 {
                    let _ = f.set_len(n as u64);
                }
                Ok(())
            })
        }
    };
    if was {
        immutable(path, true);
    }
    done
}

/// The variables through the calls of Windows. They need the privilege SeSystemEnvironmentPrivilege.
#[cfg(windows)]
pub struct Firmware;

#[cfg(windows)]
impl Firmware {
    /// Turns the privilege on. Without it each call answers "denied".
    pub fn open() -> Firmware {
        use windows_sys::Win32::Foundation::{CloseHandle, LUID};
        use windows_sys::Win32::Security::{AdjustTokenPrivileges, LookupPrivilegeValueW, LUID_AND_ATTRIBUTES, SE_PRIVILEGE_ENABLED, SE_SYSTEM_ENVIRONMENT_NAME, TOKEN_ADJUST_PRIVILEGES, TOKEN_PRIVILEGES};
        use windows_sys::Win32::System::Threading::{GetCurrentProcess, OpenProcessToken};
        // SAFETY: the token and the structures live until the end of the calls.
        unsafe {
            let mut token = std::ptr::null_mut();
            if OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &mut token) != 0 {
                let mut luid: LUID = std::mem::zeroed();
                if LookupPrivilegeValueW(std::ptr::null(), SE_SYSTEM_ENVIRONMENT_NAME, &mut luid) != 0 {
                    let new = TOKEN_PRIVILEGES { PrivilegeCount: 1, Privileges: [LUID_AND_ATTRIBUTES { Luid: luid, Attributes: SE_PRIVILEGE_ENABLED }] };
                    AdjustTokenPrivileges(token, 0, &new, 0, std::ptr::null_mut(), std::ptr::null_mut());
                }
                CloseHandle(token);
            }
        }
        Firmware
    }
}

#[cfg(windows)]
fn guid() -> Vec<u16> {
    crate::sys::wide(&format!("{{{GLOBAL}}}"))
}

#[cfg(windows)]
fn refused(e: io::Error) -> Fail {
    // ERROR_PRIVILEGE_NOT_HELD
    match e.raw_os_error() {
        Some(1314) => Fail::new("denied", "Reading or writing start entries needs administrator rights."),
        _ => e.into(),
    }
}

#[cfg(windows)]
impl Vars for Firmware {
    fn uefi(&self) -> bool {
        use windows_sys::Win32::System::SystemInformation::{FirmwareTypeUefi, GetFirmwareType};
        let mut kind = 0;
        // SAFETY: the call writes one value.
        unsafe { GetFirmwareType(&mut kind) != 0 && kind == FirmwareTypeUefi }
    }
    /// Windows has no list of the variables: these are the usual numbers, and `Snapshot` adds the ones that a variable names.
    fn list(&self) -> Result<Vec<String>, Fail> {
        Ok((0..=0xFF).map(boot_name).collect())
    }
    fn get(&self, name: &str) -> Result<Option<Var>, Fail> {
        use windows_sys::Win32::System::WindowsProgramming::GetFirmwareEnvironmentVariableExW;
        let (name, guid) = (crate::sys::wide(name), guid());
        let mut size = 4096;
        loop {
            let mut data = vec![0u8; size];
            let mut attributes = 0;
            // SAFETY: both texts end with 0, and the buffer has the length that the call gets.
            let n = unsafe { GetFirmwareEnvironmentVariableExW(name.as_ptr(), guid.as_ptr(), data.as_mut_ptr().cast(), size as u32, &mut attributes) };
            if n != 0 {
                data.truncate(n as usize);
                return Ok(Some(Var { attributes, data }));
            }
            let e = io::Error::last_os_error();
            match e.raw_os_error() {
                // ERROR_ENVVAR_NOT_FOUND
                Some(203) => return Ok(None),
                // ERROR_INSUFFICIENT_BUFFER
                Some(122) if size < 1 << 16 => size *= 4,
                _ => return Err(refused(e)),
            }
        }
    }
    #[cfg(feature = "write")]
    fn set(&self, name: &str, var: Option<&Var>) -> Result<(), Fail> {
        use windows_sys::Win32::System::WindowsProgramming::SetFirmwareEnvironmentVariableExW;
        let (name, guid) = (crate::sys::wide(name), guid());
        // a length of 0 removes the variable
        let (data, length, attributes) = var.map_or((std::ptr::null(), 0, crate::uefi::ATTRIBUTES), |v| (v.data.as_ptr(), v.data.len() as u32, v.attributes));
        // SAFETY: both texts end with 0, and `data` has `length` bytes.
        if unsafe { SetFirmwareEnvironmentVariableExW(name.as_ptr(), guid.as_ptr(), data.cast(), length, attributes) } == 0 {
            return Err(refused(io::Error::last_os_error()));
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::job::Out;
    use std::sync::atomic::AtomicBool;
    use std::sync::{Arc, Mutex};

    struct Buffer(Arc<Mutex<Vec<u8>>>);
    impl io::Write for Buffer {
        fn write(&mut self, b: &[u8]) -> io::Result<usize> {
            self.0.lock().unwrap().extend_from_slice(b);
            Ok(b.len())
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    fn ask(vars: &dyn Vars) -> (Vec<Value>, Value) {
        let text = Arc::new(Mutex::new(Vec::new()));
        let out: Out = Arc::new(Mutex::new(Box::new(Buffer(text.clone()))));
        let job = Job::new(3, None, None, Default::default(), Arc::new(AtomicBool::new(false)), out);
        let done = report(vars, &job).unwrap();
        let rows = String::from_utf8(text.lock().unwrap().clone()).unwrap().lines().map(|l| serde_json::from_str(l).unwrap()).collect();
        (rows, done)
    }

    #[test]
    fn the_rows_of_the_reader() {
        let fake = crate::uefi::Fake::default();
        fake.put("BootOrder", vec![0, 0]);
        fake.put("Timeout", vec![3, 0]);
        fake.put("Boot0000", vec![1]);
        let (rows, done) = ask(&fake);
        assert_eq!(done, json!({"uefi": true, "timeout": 3}));
        assert_eq!(rows.len(), 1);
        assert_eq!((&rows[0]["event"], &rows[0]["id"], &rows[0]["readable"]), (&json!("row"), &json!(3), &json!(false)));
        fake.0.lock().unwrap().bios = true;
        assert_eq!(ask(&fake), (Vec::new(), json!({"uefi": false, "timeout": null})));
    }

    #[test]
    fn a_folder_in_the_place_of_efivarfs() {
        let dir = std::env::temp_dir().join(format!("cq-efivars-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir(&dir).unwrap();
        std::fs::write(dir.join(format!("BootOrder-{GLOBAL}")), [7, 0, 0, 0, 1, 0]).unwrap();
        std::fs::write(dir.join(format!("Boot0001-{GLOBAL}")), [7, 0, 0, 0, 9]).unwrap();
        std::fs::write(dir.join("Boot0002-00000000-0000-0000-0000-000000000000"), [7, 0, 0, 0, 9]).unwrap();
        let fs = Efivarfs { dir: dir.clone(), uefi: true };
        let mut names = fs.list().unwrap();
        names.sort();
        assert_eq!(names, ["Boot0001", "BootOrder"]);
        assert_eq!(fs.get("BootOrder").unwrap(), Some(Var { attributes: 7, data: vec![1, 0] }));
        assert_eq!(fs.get("BootNext").unwrap(), None);
        #[cfg(feature = "write")]
        {
            fs.set("BootOrder", Some(&Var { attributes: 7, data: vec![2, 0, 1, 0] })).unwrap();
            assert_eq!(std::fs::read(dir.join(format!("BootOrder-{GLOBAL}"))).unwrap(), [7, 0, 0, 0, 2, 0, 1, 0]);
            fs.set("BootOrder", Some(&Var { attributes: 7, data: vec![3, 0] })).unwrap();
            assert_eq!(fs.get("BootOrder").unwrap().unwrap().data, [3, 0]);
            fs.set("BootOrder", None).unwrap();
            fs.set("BootOrder", None).unwrap();
            assert_eq!(fs.get("BootOrder").unwrap(), None);
        }
        std::fs::remove_dir_all(dir).unwrap();
    }
}
