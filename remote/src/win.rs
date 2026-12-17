//! The Windows-API module: the only module with `unsafe` (lib.rs denies it everywhere else).
//!
//! It makes the private pipe, checks which process connected, keeps credentials in Credential Manager and
//! connects SMB shares that have no drive letter. Each function gives a safe interface; each `unsafe` block says
//! why the call is sound.

use std::ffi::c_void;
use std::io;
use std::os::windows::io::AsRawHandle;
use std::ptr::{null, null_mut};

use tokio::net::windows::named_pipe::{NamedPipeServer, ServerOptions};
use windows_sys::Win32::Foundation::{CloseHandle, LocalFree, ERROR_NOT_FOUND, HANDLE, HLOCAL};
use windows_sys::Win32::NetworkManagement::WNet::{
    WNetAddConnection2W, WNetCancelConnection2W, NETRESOURCEW, RESOURCETYPE_DISK,
};
use windows_sys::Win32::Security::Authorization::{
    ConvertSidToStringSidW, ConvertStringSecurityDescriptorToSecurityDescriptorW, SDDL_REVISION_1,
};
use windows_sys::Win32::Security::Credentials::{
    CredDeleteW, CredFree, CredReadW, CredWriteW, CREDENTIALW, CRED_PERSIST_LOCAL_MACHINE, CRED_TYPE_GENERIC,
};
use windows_sys::Win32::Security::{GetTokenInformation, TokenUser, PSECURITY_DESCRIPTOR, SECURITY_ATTRIBUTES, TOKEN_QUERY, TOKEN_USER};
use windows_sys::Win32::System::Pipes::GetNamedPipeClientProcessId;
use windows_sys::Win32::System::Threading::{GetCurrentProcess, OpenProcessToken};

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

/// Reads a NUL-terminated UTF-16 string. `p` must be NULL or point to such a string.
fn from_wide(p: *const u16) -> String {
    if p.is_null() {
        return String::new();
    }
    let mut n = 0usize;
    // SAFETY: the caller gives a NUL-terminated string; the loop stops at the NUL.
    unsafe {
        while *p.add(n) != 0 {
            n += 1;
        }
        String::from_utf16_lossy(std::slice::from_raw_parts(p, n))
    }
}

/// The SID of the user that runs this process, as a string ("S-1-5-21-...").
fn user_sid() -> io::Result<String> {
    // SAFETY: each pointer is to a local of the right type; the token handle is closed before return, and the
    // string that ConvertSidToStringSidW allocates is freed with LocalFree after it is copied.
    unsafe {
        let mut token: HANDLE = null_mut();
        if OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) == 0 {
            return Err(io::Error::last_os_error());
        }
        let mut buf = [0u64; 64]; // 512 bytes, aligned for TOKEN_USER
        let mut n = 0u32;
        let ok = GetTokenInformation(token, TokenUser, buf.as_mut_ptr() as *mut c_void, 512, &mut n);
        CloseHandle(token);
        if ok == 0 {
            return Err(io::Error::last_os_error());
        }
        let user = &*(buf.as_ptr() as *const TOKEN_USER);
        let mut s: *mut u16 = null_mut();
        if ConvertSidToStringSidW(user.User.Sid, &mut s) == 0 {
            return Err(io::Error::last_os_error());
        }
        let out = from_wide(s);
        LocalFree(s as HLOCAL);
        Ok(out)
    }
}

/// Makes the one instance of the pipe `name`. Only this Windows user can open it, no other machine can, and the
/// call fails when the name exists already (another process squats on it).
pub fn create_pipe(name: &str) -> io::Result<NamedPipeServer> {
    let sddl = wide(&format!("D:P(A;;GA;;;{})", user_sid()?));
    let mut sd: PSECURITY_DESCRIPTOR = null_mut();
    // SAFETY: sddl is NUL-terminated; sd gets a descriptor that LocalFree frees below, after the pipe exists (the
    // pipe keeps its own copy of the descriptor).
    unsafe {
        if ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.as_ptr(), SDDL_REVISION_1, &mut sd, null_mut()) == 0 {
            return Err(io::Error::last_os_error());
        }
        let mut sa = SECURITY_ATTRIBUTES {
            nLength: std::mem::size_of::<SECURITY_ATTRIBUTES>() as u32,
            lpSecurityDescriptor: sd,
            bInheritHandle: 0,
        };
        let pipe = ServerOptions::new()
            .first_pipe_instance(true)
            .reject_remote_clients(true)
            .max_instances(1)
            .in_buffer_size(1 << 16)
            .out_buffer_size(1 << 16)
            .create_with_security_attributes_raw(name, &mut sa as *mut SECURITY_ATTRIBUTES as *mut c_void);
        LocalFree(sd as HLOCAL);
        pipe
    }
}

/// The process id of the client on the other end of the pipe.
pub fn pipe_client_pid(pipe: &NamedPipeServer) -> io::Result<u32> {
    let mut pid = 0u32;
    // SAFETY: the handle is the pipe's own and stays open while `pipe` is borrowed.
    if unsafe { GetNamedPipeClientProcessId(pipe.as_raw_handle() as HANDLE, &mut pid) } == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(pid)
}

/// A credential from Credential Manager.
pub struct Credential {
    pub user: String,
    pub secret: String,
}

fn target(key: &str) -> Vec<u16> {
    wide(&format!("Conqueror/remote/{key}"))
}

/// Saves a credential for this Windows user on this machine (not roaming).
pub fn cred_write(key: &str, user: &str, secret: &str) -> io::Result<()> {
    let mut t = target(key);
    let mut u = wide(user);
    let mut blob = secret.as_bytes().to_vec();
    let cred = CREDENTIALW {
        Type: CRED_TYPE_GENERIC,
        TargetName: t.as_mut_ptr(),
        CredentialBlobSize: blob.len() as u32,
        CredentialBlob: blob.as_mut_ptr(),
        Persist: CRED_PERSIST_LOCAL_MACHINE,
        UserName: u.as_mut_ptr(),
        ..Default::default()
    };
    // SAFETY: every pointer in cred points into a local that lives until the call returns.
    let ok = unsafe { CredWriteW(&cred, 0) };
    blob.fill(0);
    if ok == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

/// The saved credential, or None when there is none.
pub fn cred_read(key: &str) -> io::Result<Option<Credential>> {
    let t = target(key);
    let mut p: *mut CREDENTIALW = null_mut();
    // SAFETY: on success p points to a CREDENTIALW that CredFree releases after its fields are copied.
    unsafe {
        if CredReadW(t.as_ptr(), CRED_TYPE_GENERIC, 0, &mut p) == 0 {
            let e = io::Error::last_os_error();
            if e.raw_os_error() == Some(ERROR_NOT_FOUND as i32) {
                return Ok(None);
            }
            return Err(e);
        }
        let c = &*p;
        let blob = if c.CredentialBlob.is_null() {
            &[][..]
        } else {
            std::slice::from_raw_parts(c.CredentialBlob, c.CredentialBlobSize as usize)
        };
        let out = Credential { user: from_wide(c.UserName), secret: String::from_utf8_lossy(blob).into_owned() };
        CredFree(p as *const c_void);
        Ok(Some(out))
    }
}

pub fn cred_delete(key: &str) -> io::Result<()> {
    let t = target(key);
    // SAFETY: t is NUL-terminated.
    if unsafe { CredDeleteW(t.as_ptr(), CRED_TYPE_GENERIC, 0) } == 0 {
        let e = io::Error::last_os_error();
        if e.raw_os_error() != Some(ERROR_NOT_FOUND as i32) {
            return Err(e);
        }
    }
    Ok(())
}

/// Connects \\server\share for this logon session without a drive letter. user and password None: the current
/// Windows credentials.
pub fn smb_connect(unc: &str, user: Option<&str>, password: Option<&str>) -> io::Result<()> {
    let mut remote = wide(unc);
    let u = user.map(wide);
    let p = password.map(wide);
    let res = NETRESOURCEW { dwType: RESOURCETYPE_DISK, lpRemoteName: remote.as_mut_ptr(), ..Default::default() };
    // SAFETY: every pointer is NULL or points into a local that lives until the call returns.
    let err = unsafe {
        WNetAddConnection2W(
            &res,
            p.as_ref().map_or(null(), |v| v.as_ptr()),
            u.as_ref().map_or(null(), |v| v.as_ptr()),
            0,
        )
    };
    if err != 0 {
        return Err(io::Error::from_raw_os_error(err as i32));
    }
    Ok(())
}

pub fn smb_disconnect(unc: &str) {
    let w = wide(unc);
    // SAFETY: w is NUL-terminated.
    unsafe {
        WNetCancelConnection2W(w.as_ptr(), 0, 0);
    }
}

/// Windows Hello: a key that the TPM keeps for this Windows user, used through `KeyCredentialManager`. Hello signs a
/// fixed challenge with RSASSA-PKCS1-v1_5, which gives the same signature each time, so the hash of the signature
/// can unseal a copy of the identity key. Each function blocks while Hello asks for the PIN, the face or the
/// finger: call them on a blocking thread.
pub mod hello {
    use windows::core::{Array, HSTRING};
    use windows::Security::Credentials::{KeyCredential, KeyCredentialCreationOption, KeyCredentialManager, KeyCredentialStatus};
    use windows::Security::Cryptography::CryptographicBuffer;

    const NAME: &str = "Conqueror network";

    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum HelloError {
        /// The user cancelled the prompt.
        Cancelled,
        /// Hello is not set up on this computer, or the key is not there.
        NotAvailable,
        Failed(String),
    }

    fn fail(e: windows::core::Error) -> HelloError {
        HelloError::Failed(e.message().to_string())
    }

    fn status(s: KeyCredentialStatus) -> Result<(), HelloError> {
        match s {
            KeyCredentialStatus::Success => Ok(()),
            KeyCredentialStatus::UserCanceled => Err(HelloError::Cancelled),
            KeyCredentialStatus::NotFound | KeyCredentialStatus::UserPrefersPassword => Err(HelloError::NotAvailable),
            _ => Err(HelloError::Failed("Windows Hello did not sign.".into())),
        }
    }

    /// True when Windows Hello is set up for this user.
    pub fn available() -> bool {
        KeyCredentialManager::IsSupportedAsync().and_then(|op| op.join()).unwrap_or(false)
    }

    fn sign_with(cred: &KeyCredential, challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let buf = CryptographicBuffer::CreateFromByteArray(challenge).map_err(fail)?;
        let r = cred.RequestSignAsync(&buf).and_then(|op| op.join()).map_err(fail)?;
        status(r.Status().map_err(fail)?)?;
        let mut out = Array::<u8>::new();
        CryptographicBuffer::CopyToByteArray(&r.Result().map_err(fail)?, &mut out).map_err(fail)?;
        Ok(out.to_vec())
    }

    /// Makes a new Hello key (it replaces an old one) and signs the challenge with it.
    pub fn create_and_sign(challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let r = KeyCredentialManager::RequestCreateAsync(&HSTRING::from(NAME), KeyCredentialCreationOption::ReplaceExisting)
            .and_then(|op| op.join())
            .map_err(fail)?;
        status(r.Status().map_err(fail)?)?;
        sign_with(&r.Credential().map_err(fail)?, challenge)
    }

    /// Signs the challenge with the Hello key that exists.
    pub fn sign(challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let r = KeyCredentialManager::OpenAsync(&HSTRING::from(NAME)).and_then(|op| op.join()).map_err(fail)?;
        status(r.Status().map_err(fail)?)?;
        sign_with(&r.Credential().map_err(fail)?, challenge)
    }

    pub fn delete() {
        let _ = KeyCredentialManager::DeleteAsync(&HSTRING::from(NAME)).and_then(|op| op.join());
    }
}

/// True when a connected network is one that Windows calls public (a café, an airport). The Conqueror network
/// with "only on private networks" does not listen or announce then. False when Windows can not tell.
pub fn on_public_network() -> bool {
    use windows::Win32::Networking::NetworkListManager::{
        INetwork, INetworkListManager, NetworkListManager, NLM_ENUM_NETWORK_CONNECTED, NLM_NETWORK_CATEGORY_PUBLIC,
    };
    use windows::Win32::System::Com::{CoCreateInstance, CoInitializeEx, CLSCTX_ALL, COINIT_MULTITHREADED};
    // SAFETY: COM calls on this thread, after CoInitializeEx; each interface is a counted reference that the
    // `windows` crate releases. `Next` gets a slice of one element and a pointer to a local count.
    unsafe {
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
        let Ok(nlm) = CoCreateInstance::<_, INetworkListManager>(&NetworkListManager, None, CLSCTX_ALL) else { return false };
        let Ok(nets) = nlm.GetNetworks(NLM_ENUM_NETWORK_CONNECTED) else { return false };
        loop {
            let mut one: [Option<INetwork>; 1] = [None];
            let mut fetched = 0u32;
            if nets.Next(&mut one, Some(&mut fetched)).is_err() || fetched == 0 {
                return false;
            }
            if let Some(n) = one[0].take() {
                if n.GetCategory().is_ok_and(|c| c == NLM_NETWORK_CATEGORY_PUBLIC) {
                    return true;
                }
            }
        }
    }
}

/// The user's Downloads folder (also when the user moved it).
pub fn downloads_dir() -> Option<std::path::PathBuf> {
    use windows::Win32::System::Com::CoTaskMemFree;
    use windows::Win32::UI::Shell::{FOLDERID_Downloads, SHGetKnownFolderPath, KNOWN_FOLDER_FLAG};
    // SAFETY: SHGetKnownFolderPath gives a NUL-terminated string that the caller frees with CoTaskMemFree.
    unsafe {
        let p = SHGetKnownFolderPath(&FOLDERID_Downloads, KNOWN_FOLDER_FLAG(0), None).ok()?;
        let s = p.to_string().ok();
        CoTaskMemFree(Some(p.0 as *const c_void));
        s.map(std::path::PathBuf::from)
    }
}

/// Marks a received file as from the internet (Mark-of-the-Web: the Zone.Identifier stream), so Windows and
/// Office open it with the same care as a download.
pub fn mark_of_the_web(path: &std::path::Path, from: &str) -> io::Result<()> {
    let mut ads = path.as_os_str().to_owned();
    ads.push(":Zone.Identifier");
    let from: String = from.chars().filter(|c| !c.is_control()).take(200).collect();
    std::fs::write(ads, format!("[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=about:internet\r\nReferrerUrl=conqueror-peer:{from}\r\n"))
}
