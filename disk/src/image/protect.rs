//! `image_protect`: other programs of the user can't change or remove an image by accident. Windows: the attribute "read-only" and
//! an entry in the access list that denies a write and a delete to the group of the users. Linux: no write permission.
//! It does not stop a program that changes the access list, an administrator, or the format of the drive.
use std::io;
use std::path::{Path, PathBuf};

use super::cqimg::files;
use crate::job::Fail;

/// Sets or removes the protection of all files of an image. A failure removes what this call set. The number of files.
pub fn set(path: &Path, on: bool) -> Result<u32, Fail> {
    let list: Vec<PathBuf> = files(path);
    for (i, p) in list.iter().enumerate() {
        if !p.symlink_metadata()?.is_file() {
            return Err(Fail::unsupported("Only a file can get a protection."));
        }
        if let Err(e) = sys::set(p, on) {
            if on {
                for p in &list[..=i] {
                    let _ = sys::set(p, false);
                }
            }
            return Err(e.into());
        }
    }
    Ok(list.len() as u32)
}

/// True when each file of the image has the protection.
pub fn is_on(path: &Path) -> bool {
    files(path).iter().all(|p| sys::is_on(p).unwrap_or(false))
}

fn read_only(path: &Path, on: bool) -> io::Result<()> {
    let mut p = std::fs::metadata(path)?.permissions();
    if p.readonly() == on {
        return Ok(());
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = p.mode();
        p.set_mode(if on { mode & !0o222 } else { mode | 0o200 });
    }
    #[cfg(not(unix))]
    p.set_readonly(on);
    std::fs::set_permissions(path, p)
}

#[cfg(unix)]
mod sys {
    use super::*;
    pub fn set(path: &Path, on: bool) -> io::Result<()> {
        read_only(path, on)
    }
    pub fn is_on(path: &Path) -> io::Result<bool> {
        Ok(std::fs::metadata(path)?.permissions().readonly())
    }
}

#[cfg(windows)]
mod sys {
    use super::*;
    use std::os::windows::ffi::OsStrExt;
    use std::ptr::{null, null_mut};
    use windows_sys::Win32::Foundation::LocalFree;
    use windows_sys::Win32::Security::Authorization::{GetNamedSecurityInfoW, SetEntriesInAclW, SetNamedSecurityInfoW, DENY_ACCESS, EXPLICIT_ACCESS_W, SE_FILE_OBJECT, TRUSTEE_IS_GROUP, TRUSTEE_IS_SID, TRUSTEE_W};
    use windows_sys::Win32::Security::{CreateWellKnownSid, DeleteAce, EqualSid, GetAce, WinBuiltinUsersSid, ACCESS_DENIED_ACE, ACL, DACL_SECURITY_INFORMATION, INHERITED_ACE};
    use windows_sys::Win32::Storage::FileSystem::{DELETE, FILE_APPEND_DATA, FILE_WRITE_ATTRIBUTES, FILE_WRITE_DATA, FILE_WRITE_EA};

    /// The rights that the entry denies. An entry with exactly these is the one of Conqueror.
    const DENIED: u32 = DELETE | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES;
    const ACCESS_DENIED_ACE_TYPE: u8 = 1;

    /// Memory from `LocalAlloc`.
    struct Local(*mut core::ffi::c_void);
    impl Drop for Local {
        fn drop(&mut self) {
            // SAFETY: the system gave this memory, and nothing uses it now.
            unsafe { LocalFree(self.0) };
        }
    }

    fn wide(path: &Path) -> Vec<u16> {
        path.as_os_str().encode_wide().chain([0]).collect()
    }
    fn check(code: u32) -> io::Result<()> {
        if code == 0 { Ok(()) } else { Err(io::Error::from_raw_os_error(code as i32)) }
    }

    /// The group "Users" of this PC. The system account is not in it.
    fn users() -> io::Result<[u32; 17]> {
        let mut sid = [0u32; 17];
        let mut len = std::mem::size_of_val(&sid) as u32;
        // SAFETY: the buffer has 68 bytes, the most that a SID needs.
        if unsafe { CreateWellKnownSid(WinBuiltinUsersSid, null_mut(), sid.as_mut_ptr().cast(), &mut len) } == 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(sid)
    }

    /// The access list of the file, and the numbers of the entries of Conqueror in it.
    fn list(path: &Path) -> io::Result<(Local, *mut ACL, Vec<u32>)> {
        let mut acl: *mut ACL = null_mut();
        let mut memory = null_mut();
        let name = wide(path);
        // SAFETY: the name ends with 0, and the two pointers get values that live as long as `memory`.
        check(unsafe { GetNamedSecurityInfoW(name.as_ptr(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, null_mut(), null_mut(), &mut acl, null_mut(), &mut memory) })?;
        let memory = Local(memory);
        let mut sid = users()?;
        let mut ours = Vec::new();
        if !acl.is_null() {
            // SAFETY: `acl` is a valid list of the system, and `GetAce` gives only entries that are in it.
            unsafe {
                for i in 0..u32::from((*acl).AceCount) {
                    let mut ace = null_mut();
                    if GetAce(acl, i, &mut ace) == 0 {
                        return Err(io::Error::last_os_error());
                    }
                    let ace: *mut ACCESS_DENIED_ACE = ace.cast();
                    let h = (*ace).Header;
                    if h.AceType == ACCESS_DENIED_ACE_TYPE && u32::from(h.AceFlags) & INHERITED_ACE == 0 && (*ace).Mask == DENIED {
                        let other = (&raw mut (*ace).SidStart).cast();
                        if EqualSid(other, sid.as_mut_ptr().cast()) != 0 {
                            ours.push(i);
                        }
                    }
                }
            }
        }
        Ok((memory, acl, ours))
    }

    fn write(path: &Path, acl: *const ACL) -> io::Result<()> {
        let name = wide(path);
        // SAFETY: the name ends with 0, and the caller has a valid list.
        check(unsafe { SetNamedSecurityInfoW(name.as_ptr(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, null_mut(), null_mut(), acl, null()) })
    }

    pub fn set(path: &Path, on: bool) -> io::Result<()> {
        let (_memory, acl, ours) = list(path)?;
        if !on {
            if !ours.is_empty() {
                for i in ours.iter().rev() {
                    // SAFETY: the entry is in the list.
                    if unsafe { DeleteAce(acl, *i) } == 0 {
                        return Err(io::Error::last_os_error());
                    }
                }
                write(path, acl)?;
            }
            return read_only(path, false);
        }
        // the entry denies a change of the attributes, so the attribute comes first
        if ours.is_empty() {
            read_only(path, true)?;
            if acl.is_null() {
                // FAT32 and exFAT have no access lists: the attribute alone stays
                return Ok(());
            }
            let mut sid = users()?;
            // SAFETY: all zeros is a valid value of the structure.
            let mut e: EXPLICIT_ACCESS_W = unsafe { std::mem::zeroed() };
            (e.grfAccessPermissions, e.grfAccessMode) = (DENIED, DENY_ACCESS);
            e.Trustee = TRUSTEE_W { pMultipleTrustee: null_mut(), MultipleTrusteeOperation: 0, TrusteeForm: TRUSTEE_IS_SID, TrusteeType: TRUSTEE_IS_GROUP, ptstrName: sid.as_mut_ptr().cast() };
            let mut new: *mut ACL = null_mut();
            // SAFETY: one entry, and the old list is valid. The new list is memory of the system.
            check(unsafe { SetEntriesInAclW(1, &e, acl, &mut new) })?;
            let _new = Local(new.cast());
            write(path, new)?;
        }
        Ok(())
    }

    pub fn is_on(path: &Path) -> io::Result<bool> {
        let (_memory, acl, ours) = list(path)?;
        Ok(std::fs::metadata(path)?.permissions().readonly() && (acl.is_null() || !ours.is_empty()))
    }
}
