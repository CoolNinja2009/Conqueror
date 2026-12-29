//! The Windows-API module: the only module with `unsafe` (lib.rs denies it everywhere else).
//!
//! It makes the private pipe, checks which process connected, keeps credentials in Credential Manager and
//! connects SMB shares that have no drive letter. Each function gives a safe interface; each `unsafe` block says
//! why the call is sound.

use std::ffi::c_void;
use std::io;
use std::os::windows::io::AsRawHandle;
use std::ptr::{null, null_mut};

use tokio::net::windows::named_pipe::{ClientOptions, NamedPipeClient, NamedPipeServer, ServerOptions};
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
    pipe_instance(name, true, 1)
}

/// One instance of the pipe `name`, with the permissions of create_pipe. `first`: the call fails when the name exists.
fn pipe_instance(name: &str, first: bool, max: usize) -> io::Result<NamedPipeServer> {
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
            .first_pipe_instance(first)
            .reject_remote_clients(true)
            .max_instances(max)
            .in_buffer_size(1 << 16)
            .out_buffer_size(1 << 16)
            .create_with_security_attributes_raw(name, &mut sa as *mut SECURITY_ATTRIBUTES as *mut c_void);
        LocalFree(sd as HLOCAL);
        pipe
    }
}

/// Connects to a pipe of this computer.
pub async fn connect_pipe(name: &str) -> io::Result<NamedPipeClient> {
    ClientOptions::new().open(name)
}

/// A pipe that accepts more than one client (dl/share.rs).
pub struct Listener {
    name: String,
    next: NamedPipeServer,
}

/// Makes a pipe with a name of its own. `leaf` is a part that no other process uses.
pub fn listen(leaf: &str, _dir: &std::path::Path) -> io::Result<Listener> {
    let name = format!(r"\\.\pipe\{leaf}");
    let next = pipe_instance(&name, true, 64)?;
    Ok(Listener { name, next })
}

impl Listener {
    pub fn name(&self) -> &str {
        &self.name
    }
    pub async fn accept(&mut self) -> io::Result<NamedPipeServer> {
        if let Err(e) = self.next.connect().await {
            let _ = self.next.disconnect(); // a client that left at once; the instance waits for the next one
            return Err(e);
        }
        // The next client finds an instance at once.
        let new = pipe_instance(&self.name, false, 64)?;
        Ok(std::mem::replace(&mut self.next, new))
    }
}

/// True for a name that listen() makes: a pipe of this computer.
pub fn good_listener(name: &str, leaf: &str) -> bool {
    name.strip_prefix(r"\\.\pipe\").is_some_and(|l| l.starts_with(leaf) && !l.contains('\\'))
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

/// MTP devices through Windows Portable Devices (src/win/wpd.rs).
pub mod wpd;

/// Windows Hello: a key that the TPM keeps for this Windows user, used through `KeyCredentialManager`. Hello signs a
/// fixed challenge with RSASSA-PKCS1-v1_5, which gives the same signature each time, so the hash of the signature
/// can unseal a copy of the identity key. Each function blocks while Hello asks for the PIN, the face or the
/// finger: call them on a blocking thread.
pub mod hello {
    use windows::core::{Array, HSTRING};
    use windows::Security::Credentials::{KeyCredential, KeyCredentialCreationOption, KeyCredentialManager, KeyCredentialStatus};
    use windows::Security::Cryptography::CryptographicBuffer;

    /// The name in messages.
    pub const NAME: &str = "Windows Hello";
    const KEY: &str = "Conqueror network";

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
        let r = KeyCredentialManager::RequestCreateAsync(&HSTRING::from(KEY), KeyCredentialCreationOption::ReplaceExisting)
            .and_then(|op| op.join())
            .map_err(fail)?;
        status(r.Status().map_err(fail)?)?;
        sign_with(&r.Credential().map_err(fail)?, challenge)
    }

    /// Signs the challenge with the Hello key that exists.
    pub fn sign(challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let r = KeyCredentialManager::OpenAsync(&HSTRING::from(KEY)).and_then(|op| op.join()).map_err(fail)?;
        status(r.Status().map_err(fail)?)?;
        sign_with(&r.Credential().map_err(fail)?, challenge)
    }

    pub fn delete() {
        let _ = KeyCredentialManager::DeleteAsync(&HSTRING::from(KEY)).and_then(|op| op.join());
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

/// The folder of the helper's files: %LOCALAPPDATA%\Conqueror.
pub fn state_dir() -> std::path::PathBuf {
    std::env::var_os("LOCALAPPDATA").map(std::path::PathBuf::from).unwrap_or_else(std::env::temp_dir).join("Conqueror")
}

/// Makes a folder that only this user reads. In the profile of the user, a new folder has that permission.
pub fn private_dir(d: &std::path::Path) -> io::Result<()> {
    std::fs::create_dir_all(d)
}

/// The name of the user on this computer.
pub fn user_name() -> Option<String> {
    std::env::var("USERNAME").ok()
}

/// Keeps the PC from sleep by itself while this thread lives. Call it from one thread only (Windows counts for each thread).
pub fn keep_awake(on: bool) {
    use windows_sys::Win32::System::Power::{SetThreadExecutionState, ES_CONTINUOUS, ES_SYSTEM_REQUIRED};
    // SAFETY: the call takes a number and changes only the state of this thread.
    unsafe { SetThreadExecutionState(if on { ES_CONTINUOUS | ES_SYSTEM_REQUIRED } else { ES_CONTINUOUS }) };
}

/// A console program without a console window.
pub fn background(c: &mut tokio::process::Command) {
    c.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
}

/// Ends a process and all its children (yt-dlp is a launcher that starts a second process).
pub async fn kill_tree(pid: u32) {
    let mut c = tokio::process::Command::new("taskkill.exe");
    c.args(["/PID", &pid.to_string(), "/T", "/F"]);
    background(&mut c);
    c.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
    if let Ok(mut ch) = c.spawn() {
        let _ = tokio::time::timeout(std::time::Duration::from_secs(10), ch.wait()).await;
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

/// DNS-SD (mDNS) through the Windows DNS API, beside the UDP multicast discovery of net/runtime.rs. A computer that
/// everyone can see registers "<device>._conqueror._tcp.local" with its port and a TXT record (device, public key,
/// name). Others browse for the service and resolve each instance. Needs Windows 10 1903 or later; on older versions
/// the functions return None and the UDP discovery works alone.
pub mod dnssd {
    use std::ffi::c_void;
    use std::net::Ipv4Addr;
    use tokio::sync::mpsc::UnboundedSender as Sender;

    use windows::core::{PCWSTR, PWSTR};
    use windows::Win32::Foundation::HANDLE;
    use windows::Win32::NetworkManagement::Dns::*;

    pub const SERVICE: &str = "_conqueror._tcp.local";
    const DNS_REQUEST_PENDING: u32 = 9506;

    fn wide(s: &str) -> Vec<u16> {
        s.encode_utf16().chain(std::iter::once(0)).collect()
    }

    unsafe fn text(p: PWSTR) -> String {
        if p.is_null() {
            String::new()
        } else {
            unsafe { p.to_string() }.unwrap_or_default()
        }
    }

    /// A resolved instance: its address, port and TXT pairs.
    #[derive(Debug, Clone)]
    pub struct Found {
        pub instance: String,
        pub ip: Option<Ipv4Addr>,
        pub port: u16,
        pub txt: Vec<(String, String)>,
    }

    /// A registered service; drop removes it from the network.
    pub struct Registration {
        req: *mut DNS_SERVICE_REGISTER_REQUEST,
    }
    // The request is only read by the DNS API and by Drop.
    unsafe impl Send for Registration {}
    unsafe impl Sync for Registration {}

    unsafe extern "system" fn registered(_status: u32, _ctx: *const c_void, inst: *const DNS_SERVICE_INSTANCE) {
        if !inst.is_null() {
            unsafe { DnsServiceFreeInstance(inst) };
        }
    }

    /// Registers instance ("<label>._conqueror._tcp.local") at port with the TXT pairs.
    pub fn register(label: &str, port: u16, txt: &[(&str, &str)]) -> Option<Registration> {
        let host = format!("{}.local", std::env::var("COMPUTERNAME").unwrap_or_else(|_| "conqueror".into()));
        let name = wide(&format!("{label}.{SERVICE}"));
        let host = wide(&host);
        let keys: Vec<Vec<u16>> = txt.iter().map(|(k, _)| wide(k)).collect();
        let values: Vec<Vec<u16>> = txt.iter().map(|(_, v)| wide(v)).collect();
        let kp: Vec<PCWSTR> = keys.iter().map(|k| PCWSTR(k.as_ptr())).collect();
        let vp: Vec<PCWSTR> = values.iter().map(|v| PCWSTR(v.as_ptr())).collect();
        // The instance copies the strings.
        let inst = unsafe {
            DnsServiceConstructInstance(
                PCWSTR(name.as_ptr()),
                PCWSTR(host.as_ptr()),
                None,
                None,
                port,
                0,
                0,
                txt.len() as u32,
                kp.as_ptr(),
                vp.as_ptr(),
            )
        };
        if inst.is_null() {
            return None;
        }
        let req = Box::into_raw(Box::new(DNS_SERVICE_REGISTER_REQUEST {
            Version: DNS_QUERY_REQUEST_VERSION1.0,
            InterfaceIndex: 0,
            pServiceInstance: inst,
            pRegisterCompletionCallback: Some(registered),
            pQueryContext: std::ptr::null_mut(),
            hCredentials: HANDLE::default(),
            unicastEnabled: false.into(),
        }));
        if unsafe { DnsServiceRegister(req, None) } != DNS_REQUEST_PENDING {
            unsafe {
                DnsServiceFreeInstance(inst);
                drop(Box::from_raw(req));
            }
            return None;
        }
        Some(Registration { req })
    }

    impl Drop for Registration {
        fn drop(&mut self) {
            // The DNS API completes the removal later and can still read the request then: the request and its
            // instance stay in memory (a few hundred bytes for each lock of the network).
            unsafe { DnsServiceDeRegister(self.req, None) };
        }
    }

    /// A browse that runs until it is dropped. Each instance name that it finds goes to the sender.
    pub struct Browse {
        cancel: Box<DNS_SERVICE_CANCEL>,
    }
    unsafe impl Send for Browse {}
    unsafe impl Sync for Browse {}

    unsafe extern "system" fn browsed(status: u32, ctx: *const c_void, rec: *const DNS_RECORDW) {
        if !ctx.is_null() && status == 0 {
            let tx = unsafe { &*(ctx as *const Sender<String>) };
            let mut r = rec;
            while !r.is_null() {
                let x = unsafe { &*r };
                if x.wType == DNS_TYPE_PTR.0 && x.dwTtl > 0 {
                    let _ = tx.send(unsafe { text(x.Data.PTR.pNameHost) });
                }
                r = x.pNext;
            }
        }
        if !rec.is_null() {
            unsafe { DnsFree(Some(rec as *const c_void), DnsFreeRecordList) };
        }
    }

    pub fn browse(tx: Sender<String>) -> Option<Browse> {
        // The callback can run until the cancel completes: its sender and the query name stay in memory.
        let ctx = Box::into_raw(Box::new(tx)) as *mut c_void;
        let name: &'static [u16] = Box::leak(wide(SERVICE).into_boxed_slice());
        let req = DNS_SERVICE_BROWSE_REQUEST {
            Version: DNS_QUERY_REQUEST_VERSION1.0,
            InterfaceIndex: 0,
            QueryName: PCWSTR(name.as_ptr()),
            Anonymous: DNS_SERVICE_BROWSE_REQUEST_0 { pBrowseCallback: Some(browsed) },
            pQueryContext: ctx,
        };
        let mut cancel = Box::new(DNS_SERVICE_CANCEL::default());
        if unsafe { DnsServiceBrowse(&req, &mut *cancel) } as u32 != DNS_REQUEST_PENDING {
            return None;
        }
        Some(Browse { cancel })
    }

    impl Drop for Browse {
        fn drop(&mut self) {
            unsafe { DnsServiceBrowseCancel(&*self.cancel) };
        }
    }

    unsafe extern "system" fn resolved(status: u32, ctx: *const c_void, inst: *const DNS_SERVICE_INSTANCE) {
        // The callback owns the sender: it runs one time for each resolve.
        let tx = unsafe { Box::from_raw(ctx as *mut Sender<Found>) };
        if status == 0 && !inst.is_null() {
            let i = unsafe { &*inst };
            let mut txt = Vec::new();
            for k in 0..i.dwPropertyCount as usize {
                unsafe { txt.push((text(*i.keys.add(k)), text(*i.values.add(k)))) };
            }
            let ip = if i.ip4Address.is_null() { None } else { Some(Ipv4Addr::from(u32::from_be(unsafe { *i.ip4Address }))) };
            let _ = tx.send(Found { instance: unsafe { text(i.pszInstanceName) }, ip, port: i.wPort, txt });
        }
        if !inst.is_null() {
            unsafe { DnsServiceFreeInstance(inst) };
        }
    }

    /// Starts to resolve an instance; the result (if any) goes to the sender.
    pub fn resolve(instance: &str, tx: Sender<Found>) -> bool {
        let mut name = wide(instance);
        let ctx = Box::into_raw(Box::new(tx));
        let req = DNS_SERVICE_RESOLVE_REQUEST {
            Version: DNS_QUERY_REQUEST_VERSION1.0,
            InterfaceIndex: 0,
            QueryName: PWSTR(name.as_mut_ptr()),
            pResolveCompletionCallback: Some(resolved),
            pQueryContext: ctx as *mut c_void,
        };
        let mut cancel = DNS_SERVICE_CANCEL::default();
        if unsafe { DnsServiceResolve(&req, &mut cancel) } as u32 != DNS_REQUEST_PENDING {
            unsafe { drop(Box::from_raw(ctx)) };
            return false;
        }
        // The query name stays in memory, because the DNS API can read it until the resolve ends. The cancel handle
        // is not kept: a resolve ends by itself.
        std::mem::forget(name);
        true
    }
}

#[cfg(test)]
mod dnssd_tests {
    use super::dnssd;

    /// Registers an instance on this computer, then finds and resolves it. It uses the real mDNS service of
    /// Windows, so it runs only on request: cargo test --release -- --ignored dnssd
    #[tokio::test]
    #[ignore = "uses the mDNS service of Windows and the network"]
    async fn dnssd_finds_itself() {
        let label = format!("test{}", std::process::id());
        let reg = dnssd::register(&label, 40123, &[("v", "1"), ("n", "Ana ä")]).expect("register");
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel();
        let _b = dnssd::browse(tx).expect("browse");
        let want = format!("{label}.{}", dnssd::SERVICE);
        let found = tokio::time::timeout(std::time::Duration::from_secs(20), async {
            loop {
                let n = rx.recv().await.unwrap();
                if n.eq_ignore_ascii_case(&want) {
                    return n;
                }
            }
        })
        .await
        .expect("browse found the instance");
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel();
        assert!(dnssd::resolve(&found, tx));
        let f = tokio::time::timeout(std::time::Duration::from_secs(20), rx.recv()).await.expect("resolve").unwrap();
        assert_eq!(f.port, 40123);
        assert!(f.txt.iter().any(|(k, v)| k == "n" && v == "Ana ä"), "{:?}", f.txt);
        drop(reg);
    }
}

/// The text of the Windows clipboard, for the clipboard sync of the Conqueror network.
pub mod clip {
    use std::ptr::null_mut;

    use windows_sys::Win32::Foundation::HWND;
    use windows_sys::Win32::System::DataExchange::{
        CloseClipboard, EmptyClipboard, GetClipboardData, GetClipboardSequenceNumber, IsClipboardFormatAvailable, OpenClipboard,
        SetClipboardData,
    };
    use windows_sys::Win32::Foundation::GlobalFree;
    use windows_sys::Win32::System::Memory::{GlobalAlloc, GlobalLock, GlobalSize, GlobalUnlock, GMEM_MOVEABLE};
    use windows_sys::Win32::UI::WindowsAndMessaging::{CreateWindowExW, DestroyWindow, HWND_MESSAGE};

    const CF_UNICODETEXT: u32 = 13;

    /// Changes each time the clipboard changes.
    pub fn seq() -> u32 {
        unsafe { GetClipboardSequenceNumber() }
    }

    /// Opens the clipboard; another program can hold it for a moment, so it tries a few times.
    fn open(owner: HWND) -> bool {
        for _ in 0..10 {
            if unsafe { OpenClipboard(owner) } != 0 {
                return true;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        false
    }

    pub fn text() -> Option<String> {
        if unsafe { IsClipboardFormatAvailable(CF_UNICODETEXT) } == 0 || !open(null_mut()) {
            return None;
        }
        let mut out = None;
        unsafe {
            let h = GetClipboardData(CF_UNICODETEXT);
            if !h.is_null() {
                let p = GlobalLock(h) as *const u16;
                if !p.is_null() {
                    let n = GlobalSize(h) / 2;
                    let s = std::slice::from_raw_parts(p, n);
                    let len = s.iter().position(|&c| c == 0).unwrap_or(n);
                    out = Some(String::from_utf16_lossy(&s[..len]));
                    GlobalUnlock(h);
                }
            }
            CloseClipboard();
        }
        out
    }

    /// Puts text on the clipboard. The clipboard needs an owner window: a message-only window for this call.
    pub fn set(text: &str) -> bool {
        let class: Vec<u16> = "STATIC\0".encode_utf16().collect();
        let wnd = unsafe {
            CreateWindowExW(0, class.as_ptr(), std::ptr::null(), 0, 0, 0, 0, 0, HWND_MESSAGE, null_mut(), null_mut(), std::ptr::null())
        };
        if wnd.is_null() {
            return false;
        }
        let w: Vec<u16> = text.encode_utf16().chain(std::iter::once(0)).collect();
        let mut ok = false;
        if open(wnd) {
            unsafe {
                EmptyClipboard();
                let h = GlobalAlloc(GMEM_MOVEABLE, w.len() * 2);
                if !h.is_null() {
                    let p = GlobalLock(h) as *mut u16;
                    if !p.is_null() {
                        std::ptr::copy_nonoverlapping(w.as_ptr(), p, w.len());
                        GlobalUnlock(h);
                        ok = !SetClipboardData(CF_UNICODETEXT, h).is_null();
                    }
                    if !ok {
                        GlobalFree(h);
                    }
                }
                CloseClipboard();
            }
        }
        unsafe { DestroyWindow(wnd) };
        ok
    }
}
