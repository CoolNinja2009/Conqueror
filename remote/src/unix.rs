//! The system module on Linux. lib.rs gives it the name `win`, so the other modules call the same functions on each
//! system. It has the private socket, the saved passwords (Secret Service), the clipboard and the search for other
//! computers (mDNS).
//!
//! Not on Linux: shares with a UNC path, and phones through WPD (ADB works).

use std::collections::HashMap;
use std::io;
use std::os::unix::fs::PermissionsExt;

use tokio::net::{UnixListener, UnixStream};

// ---- the private socket ---------------------------------------------------------------------------------------------

/// The socket that Conqueror connects to. Drop removes its file.
pub struct PipeServer {
    listener: UnixListener,
    path: String,
}

impl PipeServer {
    pub async fn accept(&self) -> io::Result<UnixStream> {
        Ok(self.listener.accept().await?.0)
    }
}

impl Drop for PipeServer {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.path);
    }
}

/// Makes the socket. Its folder belongs to this user and no other user can open it (plat_pipe_name makes it so). The
/// call fails when the name exists.
pub fn create_pipe(name: &str) -> io::Result<PipeServer> {
    let dir = std::path::Path::new(name).parent().ok_or(io::ErrorKind::InvalidInput)?;
    if std::fs::symlink_metadata(dir)?.permissions().mode() & 0o077 != 0 {
        return Err(io::Error::new(io::ErrorKind::PermissionDenied, "other users can open the folder of the socket"));
    }
    let listener = UnixListener::bind(name)?;
    let s = PipeServer { listener, path: name.into() };
    std::fs::set_permissions(name, std::fs::Permissions::from_mode(0o600))?;
    Ok(s)
}

/// Connects to a socket of this user.
pub async fn connect_pipe(name: &str) -> io::Result<UnixStream> {
    UnixStream::connect(name).await
}

/// A socket that accepts more than one client (dl/share.rs).
pub struct Listener(PipeServer);

/// Makes a socket with a name of its own in the runtime folder of the user, or in `dir` when there is none. `leaf` is a
/// part that no other process uses.
pub fn listen(leaf: &str, dir: &std::path::Path) -> io::Result<Listener> {
    let run = std::env::var_os("XDG_RUNTIME_DIR").map(std::path::PathBuf::from).filter(|p| p.is_absolute() && p.is_dir());
    let dir = run.map(|r| r.join("conqueror")).unwrap_or_else(|| dir.to_owned());
    private_dir(&dir)?;
    Ok(Listener(create_pipe(&dir.join(leaf).to_string_lossy())?))
}

impl Listener {
    pub fn name(&self) -> &str {
        &self.0.path
    }
    pub async fn accept(&mut self) -> io::Result<UnixStream> {
        let s = self.0.accept().await?;
        pipe_client_pid(&s)?; // only this user
        Ok(s)
    }
}

/// True for a name that listen() makes.
pub fn good_listener(name: &str, leaf: &str) -> bool {
    let p = std::path::Path::new(name);
    p.is_absolute() && p.file_name().is_some_and(|f| f.to_string_lossy().starts_with(leaf))
}

/// The process at the other end, when it belongs to this user.
pub fn pipe_client_pid(s: &UnixStream) -> io::Result<u32> {
    let c = s.peer_cred()?;
    let me = rustix::process::getuid().as_raw();
    match c.pid() {
        Some(pid) if c.uid() == me => Ok(pid as u32),
        _ => Err(io::ErrorKind::PermissionDenied.into()),
    }
}

// ---- passwords ------------------------------------------------------------------------------------------------------

/// A saved user name and password.
pub struct Credential {
    pub user: String,
    pub secret: String,
}

/// The calls of this module can run inside the runtime of the server, and the Secret Service needs a runtime of its own.
fn on_thread<T: Send + 'static>(f: impl std::future::Future<Output = Option<T>> + Send + 'static) -> Option<T> {
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        if let Ok(rt) = tokio::runtime::Builder::new_current_thread().enable_all().build() {
            let _ = tx.send(rt.block_on(f));
        }
    });
    // The service can ask the user to unlock the keyring. A window that nobody answers must not stop the sign-in.
    rx.recv_timeout(std::time::Duration::from_secs(60)).ok().flatten()
}

fn attributes(key: &str) -> HashMap<String, String> {
    HashMap::from([("application".into(), "conqueror".into()), ("key".into(), format!("Conqueror/remote/{key}"))])
}

mod vault {
    use super::attributes;
    use secret_service::{EncryptionType, SecretService};

    /// Tests set CONQUEROR_NO_KEYRING, so that they never change the keyring of the user.
    fn off() -> bool {
        std::env::var_os("CONQUEROR_NO_KEYRING").is_some()
    }

    /// Some when there is a keyring for passwords.
    pub async fn present() -> Option<()> {
        if off() {
            return None;
        }
        SecretService::connect(EncryptionType::Dh).await.ok()?.get_default_collection().await.ok().map(|_| ())
    }

    pub async fn write(key: String, user: String, secret: String) -> Option<()> {
        if off() {
            return None;
        }
        let s = SecretService::connect(EncryptionType::Dh).await.ok()?;
        let c = s.get_default_collection().await.ok()?;
        if c.is_locked().await.ok()? {
            c.unlock().await.ok()?;
        }
        let mut a = attributes(&key);
        for old in c.search_items(a.iter().map(|(k, v)| (k.as_str(), v.as_str())).collect()).await.ok()? {
            let _ = old.delete().await;
        }
        a.insert("user".into(), user);
        let a = a.iter().map(|(k, v)| (k.as_str(), v.as_str())).collect();
        c.create_item(&format!("Conqueror: {key}"), a, secret.as_bytes(), true, "text/plain").await.ok()?;
        Some(())
    }

    pub async fn read(key: String) -> Option<(String, String)> {
        if off() {
            return None;
        }
        let s = SecretService::connect(EncryptionType::Dh).await.ok()?;
        let a = attributes(&key);
        let found = s.search_items(a.iter().map(|(k, v)| (k.as_str(), v.as_str())).collect()).await.ok()?;
        let item = match found.unlocked.first() {
            Some(i) => i,
            None => {
                let i = found.locked.first()?;
                i.unlock().await.ok()?;
                i
            }
        };
        let user = item.get_attributes().await.ok()?.get("user").cloned().unwrap_or_default();
        Some((user, String::from_utf8_lossy(&item.get_secret().await.ok()?).into_owned()))
    }

    pub async fn delete(key: String) -> Option<()> {
        if off() {
            return None;
        }
        let s = SecretService::connect(EncryptionType::Dh).await.ok()?;
        let a = attributes(&key);
        let found = s.search_items(a.iter().map(|(k, v)| (k.as_str(), v.as_str())).collect()).await.ok()?;
        for i in found.unlocked.iter().chain(found.locked.iter()) {
            let _ = i.delete().await;
        }
        Some(())
    }
}

/// Saves a user name and password in the keyring of the user. Without a Secret Service (or with a locked one), they stay in
/// this process until it ends.
pub fn cred_write(key: &str, user: &str, secret: &str) -> io::Result<()> {
    if on_thread(vault::write(key.into(), user.into(), secret.into())).is_none() {
        crate::open::session_put(key, user, secret);
    }
    Ok(())
}

pub fn cred_read(key: &str) -> io::Result<Option<Credential>> {
    Ok(on_thread(vault::read(key.into())).map(|(user, secret)| Credential { user, secret }))
}

pub fn cred_delete(key: &str) -> io::Result<()> {
    on_thread(vault::delete(key.into()));
    Ok(())
}

// ---- shares of Windows computers ------------------------------------------------------------------------------------

pub fn smb_connect(_unc: &str, _user: Option<&str>, _password: Option<&str>) -> io::Result<()> {
    Err(io::Error::new(io::ErrorKind::Unsupported, "Conqueror for Linux can't connect a Windows share. Mount it with the system, then open its folder."))
}

pub fn smb_disconnect(_unc: &str) {}

// ---- the keyring in place of Windows Hello --------------------------------------------------------------------------------------------------

/// The part of Windows Hello has the keyring of the user here: a random key in the Secret Service signs the challenge, so the
/// network unlocks when the keyring is open (after the sign-in to the desktop).
pub mod hello {
    use super::{on_thread, vault};
    use hmac::{Hmac, Mac};

    pub const NAME: &str = "The keyring";
    const KEY: &str = "network-identity";

    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum HelloError {
        Cancelled,
        NotAvailable,
        Failed(String),
    }

    /// True when the desktop has a keyring.
    pub fn available() -> bool {
        on_thread(vault::present()).is_some()
    }

    fn sign_with(key: &str, challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let mut m = Hmac::<sha2::Sha256>::new_from_slice(key.as_bytes()).map_err(|e| HelloError::Failed(e.to_string()))?;
        m.update(challenge);
        Ok(m.finalize().into_bytes().to_vec())
    }

    /// Makes a new key (it replaces an old one) and signs the challenge with it.
    pub fn create_and_sign(challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let mut b = [0u8; 32];
        getrandom::fill(&mut b).map_err(|e| HelloError::Failed(e.to_string()))?;
        let key = hex::encode(b);
        on_thread(vault::write(KEY.into(), String::new(), key.clone())).ok_or(HelloError::NotAvailable)?;
        sign_with(&key, challenge)
    }

    /// Signs the challenge with the key that exists.
    pub fn sign(challenge: &[u8]) -> Result<Vec<u8>, HelloError> {
        let (_, key) = on_thread(vault::read(KEY.into())).ok_or(HelloError::NotAvailable)?;
        sign_with(&key, challenge)
    }

    pub fn delete() {
        on_thread(vault::delete(KEY.into()));
    }
}

// ---- networks and folders -------------------------------------------------------------------------------------------

/// True when NetworkManager has an active Wi-Fi network without a password, or a connection in the firewall zone "public".
/// False when nothing can tell.
pub fn on_public_network() -> bool {
    let nmcli = |args: &[&str]| -> Option<String> {
        let o = std::process::Command::new("nmcli").env("LC_ALL", "C").args(args).stdin(std::process::Stdio::null()).output().ok()?;
        o.status.success().then(|| String::from_utf8_lossy(&o.stdout).into_owned())
    };
    let Some(list) = nmcli(&["-g", "UUID,TYPE", "connection", "show", "--active"]) else { return false };
    list.lines().filter_map(|l| l.split_once(':')).any(|(uuid, kind)| {
        let Some(v) = nmcli(&["-g", "connection.zone,802-11-wireless-security.key-mgmt", "connection", "show", uuid]) else { return false };
        is_public(kind, &v)
    })
}

/// `v`: the zone and the kind of the password, one on each line. An open network has no second line.
fn is_public(kind: &str, v: &str) -> bool {
    let mut l = v.lines().map(str::trim);
    let zone = l.next().unwrap_or("");
    let key = l.next().unwrap_or("");
    zone == "public" || (kind.contains("wireless") && key.is_empty())
}

/// The Downloads folder: XDG_DOWNLOAD_DIR of user-dirs.dirs, else ~/Downloads.
pub fn downloads_dir() -> Option<std::path::PathBuf> {
    let home = std::path::PathBuf::from(std::env::var_os("HOME")?);
    let config = std::env::var_os("XDG_CONFIG_HOME").map(Into::into).unwrap_or_else(|| home.join(".config"));
    let text = std::fs::read_to_string(config.join("user-dirs.dirs")).unwrap_or_default();
    Some(download_entry(&text, &home).unwrap_or_else(|| home.join("Downloads")))
}

fn download_entry(text: &str, home: &std::path::Path) -> Option<std::path::PathBuf> {
    let v = text.lines().find_map(|l| l.trim().strip_prefix("XDG_DOWNLOAD_DIR="))?.trim().trim_matches('"');
    match v.strip_prefix("$HOME") {
        Some(rest) => Some(home.join(rest.trim_start_matches('/'))),
        None => v.starts_with('/').then(|| v.into()),
    }
}

/// The folder of the helper's files: $XDG_STATE_HOME/conqueror, as db_state_dir gives it to Conqueror.
pub fn state_dir() -> std::path::PathBuf {
    let base = std::env::var_os("XDG_STATE_HOME").map(std::path::PathBuf::from).filter(|p| p.is_absolute());
    base.or_else(|| std::env::var_os("HOME").map(|h| std::path::PathBuf::from(h).join(".local/state"))).unwrap_or_else(std::env::temp_dir).join("conqueror")
}

/// Makes a folder that only this user reads: it can have the sealed key of the network.
pub fn private_dir(d: &std::path::Path) -> io::Result<()> {
    std::os::unix::fs::DirBuilderExt::mode(std::fs::DirBuilder::new().recursive(true), 0o700).create(d)
}

/// The name of the user on this computer.
pub fn user_name() -> Option<String> {
    std::env::var("USER").or_else(|_| std::env::var("LOGNAME")).ok()
}

// ---- programs -------------------------------------------------------------------------------------------------------

/// Linux: the desktops have no common way without a session bus call. The PC follows its own settings.
pub fn keep_awake(_on: bool) {}

/// A program that this process starts: in a process group of its own (for kill_tree), and it ends with this process.
pub fn background(c: &mut tokio::process::Command) {
    c.process_group(0);
    // SAFETY: the closure runs in the child between fork and exec. It makes one system call and uses no memory of the heap.
    #[cfg(target_os = "linux")]
    unsafe {
        c.pre_exec(|| Ok(rustix::process::set_parent_process_death_signal(Some(rustix::process::Signal::KILL))?));
    }
}

/// Ends a process of background() and all its children.
pub async fn kill_tree(pid: u32) {
    if let Some(p) = rustix::process::Pid::from_raw(pid as i32) {
        let _ = rustix::process::kill_process_group(p, rustix::process::Signal::KILL);
    }
}

/// Marks a received file as one from another computer (user.xdg.origin.url, as browsers do). Conqueror asks for a review
/// before a rule or a plugin from such a file runs.
pub fn mark_of_the_web(path: &std::path::Path, from: &str) -> io::Result<()> {
    let from: String = from.chars().filter(|c| !c.is_control()).take(200).collect();
    xattr::set(path, "user.xdg.origin.url", format!("conqueror-peer:{from}").as_bytes())
}

// ---- mDNS -----------------------------------------------------------------------------------------------------------

/// DNS-SD beside the UDP discovery of net/runtime.rs, with an mDNS responder of our own. It shares port 5353 with Avahi.
pub mod dnssd {
    use mdns_sd::{IfKind, ServiceDaemon, ServiceEvent, ServiceInfo};
    use std::collections::HashMap;
    use std::net::Ipv4Addr;
    use std::sync::{Mutex, OnceLock};
    use tokio::sync::mpsc::UnboundedSender as Sender;

    pub const SERVICE: &str = "_conqueror._tcp.local";
    const KIND: &str = "_conqueror._tcp.local.";

    /// A resolved instance: its address, port and TXT pairs.
    #[derive(Debug, Clone)]
    pub struct Found {
        pub instance: String,
        pub ip: Option<Ipv4Addr>,
        pub port: u16,
        pub txt: Vec<(String, String)>,
    }

    fn daemon() -> Option<&'static ServiceDaemon> {
        static D: OnceLock<Option<ServiceDaemon>> = OnceLock::new();
        D.get_or_init(|| {
            let d = ServiceDaemon::new().ok()?;
            // The bridges of containers and virtual machines: another computer can't reach their addresses.
            let names = std::fs::read_dir("/sys/class/net").into_iter().flatten().flatten().filter_map(|e| e.file_name().into_string().ok());
            let inside: Vec<IfKind> = names.filter(|n| virtual_bridge(n)).map(IfKind::Name).collect();
            if !inside.is_empty() {
                let _ = d.disable_interface(inside);
            }
            Some(d)
        })
        .as_ref()
    }

    pub(super) fn virtual_bridge(name: &str) -> bool {
        ["docker", "br-", "veth", "virbr", "podman", "vboxnet", "vmnet", "lxc", "cni"].iter().any(|p| name.starts_with(p))
    }

    /// The instances that the browse resolved: resolve() answers from them.
    fn seen() -> &'static Mutex<HashMap<String, Found>> {
        static M: OnceLock<Mutex<HashMap<String, Found>>> = OnceLock::new();
        M.get_or_init(Default::default)
    }

    /// A registered service; drop removes it from the network.
    pub struct Registration {
        full: String,
    }

    pub fn register(label: &str, port: u16, txt: &[(&str, &str)]) -> Option<Registration> {
        let host = std::fs::read_to_string("/proc/sys/kernel/hostname").unwrap_or_default();
        let host: String = host.trim().chars().filter(|c| c.is_ascii_alphanumeric() || *c == '-').collect();
        // A name of its own: the system can have an mDNS responder that owns <hostname>.local.
        let host = format!("conqueror-{}.local.", if host.is_empty() { "linux" } else { &host });
        let info = ServiceInfo::new(KIND, label, &host, "", port, txt).ok()?.enable_addr_auto();
        let full = info.get_fullname().to_string();
        daemon()?.register(info).ok()?;
        Some(Registration { full })
    }

    impl Drop for Registration {
        fn drop(&mut self) {
            if let Some(d) = daemon() {
                let _ = d.unregister(&self.full);
            }
        }
    }

    /// A browse that runs until it is dropped. Each instance name that it finds goes to the sender.
    pub struct Browse;

    impl Drop for Browse {
        fn drop(&mut self) {
            if let Some(d) = daemon() {
                let _ = d.stop_browse(KIND);
            }
        }
    }

    pub fn browse(tx: Sender<String>) -> Option<Browse> {
        let rx = daemon()?.browse(KIND).ok()?;
        std::thread::spawn(move || {
            while let Ok(e) = rx.recv() {
                let ServiceEvent::ServiceResolved(i) = e else { continue };
                let name = i.get_fullname().trim_end_matches('.').to_string();
                let f = Found {
                    instance: name.clone(),
                    ip: i.get_addresses_v4().into_iter().find(|a| !a.is_loopback()),
                    port: i.get_port(),
                    txt: i.get_properties().iter().map(|p| (p.key().to_string(), p.val_str().to_string())).collect(),
                };
                let mut m = seen().lock().unwrap();
                if m.len() > 1000 {
                    m.clear(); // a network that sends endless names
                }
                m.insert(name.clone(), f);
                drop(m);
                if tx.send(name).is_err() {
                    return;
                }
            }
        });
        Some(Browse)
    }

    /// Gives what the browse knows of an instance to the sender.
    pub fn resolve(instance: &str, tx: Sender<Found>) -> bool {
        let f = seen().lock().unwrap().get(instance.trim_end_matches('.')).cloned();
        f.is_some_and(|f| tx.send(f).is_ok())
    }
}

// ---- the clipboard --------------------------------------------------------------------------------------------------

/// Text on the clipboard, through X11 or the data-control protocol of Wayland. This process keeps the text that it sets, so
/// one Clipboard lives as long as the process.
pub mod clip {
    use std::hash::{DefaultHasher, Hash, Hasher};
    use std::sync::Mutex;

    static BOARD: Mutex<Option<arboard::Clipboard>> = Mutex::new(None);

    fn with<T>(f: impl FnOnce(&mut arboard::Clipboard) -> Option<T>) -> Option<T> {
        let mut b = BOARD.lock().unwrap();
        if b.is_none() {
            *b = arboard::Clipboard::new().ok();
        }
        f(b.as_mut()?)
    }

    /// Changes when the text on the clipboard changes. Linux has no counter, so this reads the text: call it only when a
    /// paired computer takes the clipboard.
    pub fn seq() -> u32 {
        let mut h = DefaultHasher::new();
        text().hash(&mut h);
        h.finish() as u32
    }

    pub fn text() -> Option<String> {
        with(|b| b.get_text().ok())
    }

    pub fn set(text: &str) -> bool {
        with(|b| b.set_text(text).ok()).is_some()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn public_networks() {
        assert!(is_public("802-11-wireless", "\n\n"));
        assert!(!is_public("802-11-wireless", "\nwpa-psk\n"));
        assert!(!is_public("802-3-ethernet", "\n"));
        assert!(is_public("802-3-ethernet", "public\n"));
    }

    #[test]
    fn download_folders() {
        let h = std::path::Path::new("/home/ana");
        assert_eq!(download_entry("# x\nXDG_DOWNLOAD_DIR=\"$HOME/Heruntergeladen\"\n", h).unwrap(), h.join("Heruntergeladen"));
        assert_eq!(download_entry("XDG_DOWNLOAD_DIR=\"/data/dl\"\n", h).unwrap(), std::path::Path::new("/data/dl"));
        assert!(download_entry("XDG_DESKTOP_DIR=\"$HOME/x\"\n", h).is_none());
    }

    #[tokio::test]
    async fn socket_is_private() {
        let dir = std::env::temp_dir().join(format!("conqueror-remote-sock-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let name = dir.join("s").to_str().unwrap().to_string();
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o755)).unwrap();
        assert!(create_pipe(&name).is_err());
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o700)).unwrap();
        let s = create_pipe(&name).unwrap();
        assert!(create_pipe(&name).is_err());
        let c = UnixStream::connect(&name).await.unwrap();
        let a = s.accept().await.unwrap();
        assert_eq!(pipe_client_pid(&a).unwrap(), std::process::id());
        drop((a, c, s));
        assert!(!std::path::Path::new(&name).exists());
        std::fs::remove_dir(&dir).unwrap();
    }
    // The tests below need a service of the desktop. tools/linux/test_desktop.sh gives each one a service of its own.

    #[test]
    #[ignore]
    fn keyring() {
        assert!(on_thread(vault::write("sftp://test".into(), "ana".into(), "secret ä".into())).is_some());
        cred_write("sftp://test", "ana", "second").unwrap(); // replaces the first
        assert!(crate::open::session_get("sftp://test").is_none());
        let c = cred_read("sftp://test").unwrap().unwrap();
        assert_eq!((c.user.as_str(), c.secret.as_str()), ("ana", "second"));
        cred_delete("sftp://test").unwrap();
        assert!(cred_read("sftp://test").unwrap().is_none());

        assert!(hello::available());
        let a = hello::create_and_sign(b"challenge").unwrap();
        assert_eq!(hello::sign(b"challenge").unwrap(), a);
        assert_ne!(hello::sign(b"other").unwrap(), a);
        assert_ne!(hello::create_and_sign(b"challenge").unwrap(), a); // a new key
        hello::delete();
        assert_eq!(hello::sign(b"challenge"), Err(hello::HelloError::NotAvailable));
    }

    #[test]
    #[ignore]
    fn clipboard() {
        let before = clip::seq();
        assert!(clip::set("text ä\nof a test"));
        assert_ne!(clip::seq(), before);
        assert_eq!(clip::text().unwrap(), "text ä\nof a test");
        std::thread::sleep(std::time::Duration::from_secs(std::env::var("HOLD").ok().and_then(|v| v.parse().ok()).unwrap_or(0)));
    }

    #[tokio::test]
    #[ignore]
    async fn mdns() {
        let _r = dnssd::register("test-device", 41234, &[("v", "1"), ("n", "Ana")]).unwrap();
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel();
        let _b = dnssd::browse(tx).unwrap();
        let name = tokio::time::timeout(std::time::Duration::from_secs(10), rx.recv()).await.unwrap().unwrap();
        assert_eq!(name, "test-device._conqueror._tcp.local");
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel();
        assert!(dnssd::resolve(&name, tx));
        let f = rx.recv().await.unwrap();
        println!("{f:?}");
        assert!(!f.ip.unwrap().to_string().starts_with("172.17.")); // docker0
        assert!(f.port == 41234 && f.ip.is_some() && f.txt.contains(&("n".into(), "Ana".into())));
        tokio::time::sleep(std::time::Duration::from_secs(std::env::var("HOLD").ok().and_then(|v| v.parse().ok()).unwrap_or(0))).await;
    }
}
