//! Location URLs, credentials, known host keys and the offline cache of listings.
//!
//! A location is a server and, for S3 and SMB, the bucket or the share: sftp://user@host:22,
//! s3://endpoint/bucket, smb://server/share. Its key (scheme, host, port and bucket or share, without the user)
//! names its credential in Credential Manager, its host key and its cached listings.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, OnceLock};

use async_trait::async_trait;
use percent_encoding::percent_decode_str;
use sha2::{Digest, Sha256};

use crate::backend::{self, Backend, Loc, RError, Reader, Res};
use crate::proto::{self, Entry};
use crate::win;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Target {
    pub scheme: String,
    pub host: String,
    pub port: u16,
    pub user: Option<String>,
    /// The bucket (s3) or the share (smb).
    pub first: Option<String>,
    pub region: Option<String>,
}

#[derive(Clone)]
pub struct Cred {
    pub user: String,
    pub secret: String,
}

pub enum OpenErr {
    Auth { user: String },
    HostKey { fingerprint: String, changed: bool },
    Fail(RError),
}

impl OpenErr {
    pub fn into_error(self) -> RError {
        match self {
            OpenErr::Auth { .. } => RError::new(proto::E_AUTH, "The server refused the user name or the password."),
            OpenErr::HostKey { .. } => RError::new(proto::E_HOST_KEY, "The server's key isn't the trusted key."),
            OpenErr::Fail(e) => e,
        }
    }
}

fn default_port(scheme: &str) -> Option<u16> {
    Some(match scheme {
        "sftp" => 22,
        "ftp" | "ftps" => 21,
        "dav" | "s3+http" => 80,
        "davs" | "s3" => 443,
        "smb" => 445,
        "adb" | "mtp" => 0,
        "test" => 0,
        _ => return None,
    })
}

impl Target {
    pub fn parse(text: &str) -> Res<Target> {
        let bad = |m: &str| RError::new(proto::E_BAD_URL, m.to_string());
        let u = url::Url::parse(text).map_err(|_| bad("The address is not a valid URL."))?;
        let scheme = match u.scheme() {
            "webdav" => "dav",
            "webdavs" => "davs",
            s => s,
        }
        .to_string();
        let port = default_port(&scheme).ok_or_else(|| bad("Conqueror does not know this kind of address."))?;
        let host = u.host_str().unwrap_or("").trim_start_matches('[').trim_end_matches(']').to_string();
        if host.is_empty() && scheme != "test" {
            return Err(bad("The address has no server name."));
        }
        let user = (!u.username().is_empty()).then(|| percent_decode_str(u.username()).decode_utf8_lossy().to_string());
        let first = if scheme == "s3" || scheme == "s3+http" || scheme == "smb" {
            let f = u.path_segments().and_then(|mut s| s.next()).unwrap_or("");
            let f = percent_decode_str(f).decode_utf8_lossy().to_string();
            if !backend::good_name(&f) {
                return Err(bad(if scheme == "smb" {
                    "The address must name a share: smb://server/share."
                } else {
                    "The address must name a bucket: s3://host/bucket."
                }));
            }
            Some(f)
        } else {
            None
        };
        let region = u.query_pairs().find(|(k, _)| k == "region").map(|(_, v)| v.to_string());
        Ok(Target { port: u.port().unwrap_or(port), scheme, host, user, first, region })
    }

    /// host or host:port when the port is not the default one ([::1] for IPv6).
    pub fn authority(&self) -> String {
        let host = if self.host.contains(':') { format!("[{}]", self.host) } else { self.host.clone() };
        if Some(self.port) == default_port(&self.scheme) {
            host
        } else {
            format!("{host}:{}", self.port)
        }
    }

    /// The location's key: no user, the port always given.
    pub fn key(&self) -> String {
        let host = if self.host.contains(':') { format!("[{}]", self.host) } else { self.host.clone() };
        match &self.first {
            Some(f) => format!("{}://{host}:{}/{f}", self.scheme, self.port),
            None => format!("{}://{host}:{}", self.scheme, self.port),
        }
    }

    /// The name that the app shows: user@host/bucket.
    pub fn display(&self) -> String {
        let mut s = String::new();
        if let Some(u) = &self.user {
            s.push_str(u);
            s.push('@');
        }
        s.push_str(&self.authority());
        if let Some(f) = &self.first {
            s.push('/');
            s.push_str(f);
        }
        s
    }

    /// The user to log in as: the URL's, else the saved credential's, else the name of this user.
    pub fn user_or(&self, cred: Option<&Cred>) -> String {
        self.user
            .clone()
            .or_else(|| cred.map(|c| c.user.clone()))
            .or_else(win::user_name)
            .unwrap_or_default()
    }
}

/// The folder "remote" in win::state_dir, or <CONQUEROR_STATE_DIR>\remote (portable mode and tests), made when missing.
pub fn data_dir(sub: &str) -> PathBuf {
    let d = match std::env::var_os("CONQUEROR_STATE_DIR").filter(|d| !d.is_empty()) {
        Some(state) => PathBuf::from(state).join("remote").join(sub),
        None => win::state_dir().join("remote").join(sub),
    };
    let _ = win::private_dir(&d);
    d
}

/// The Credential Manager key of one user's password for a location: "sftp://ana@host:22". Each user of a server
/// has a password of its own. The key without a user (Target::key) keeps the last user's password, for addresses
/// that have no user name.
pub fn user_key(t: &Target, user: &str) -> String {
    let key = t.key();
    match key.split_once("://") {
        Some((scheme, rest)) => format!("{scheme}://{user}@{rest}"),
        None => key,
    }
}

/// The passwords that stay in this process until it ends: those of a portable Conqueror, and on Linux those that no keyring
/// takes.
fn session() -> &'static Mutex<HashMap<String, Cred>> {
    static M: OnceLock<Mutex<HashMap<String, Cred>>> = OnceLock::new();
    M.get_or_init(Default::default)
}

pub fn session_put(key: &str, user: &str, secret: &str) {
    session().lock().unwrap().insert(key.into(), Cred { user: user.into(), secret: secret.into() });
}

pub fn session_get(key: &str) -> Option<Cred> {
    session().lock().unwrap().get(key).cloned()
}

fn read(key: &str) -> Option<Cred> {
    session_get(key).or_else(|| win::cred_read(key).ok().flatten().map(|c| Cred { user: c.user, secret: c.secret }))
}

fn delete(key: &str) -> std::io::Result<()> {
    session().lock().unwrap().remove(key);
    win::cred_delete(key)
}

/// The saved credential of a location. A credential for another user than the URL's does not count.
pub fn credential(t: &Target) -> Option<Cred> {
    if let Some(u) = &t.user {
        if let Some(c) = read(&user_key(t, u)) {
            return Some(c);
        }
    }
    // Without a user name, or a password that an older version saved: the last user's password.
    let c = read(&t.key())?;
    if t.user.as_ref().is_some_and(|u| *u != c.user) {
        return None;
    }
    Some(c)
}

/// Saves a user's password for a location, and makes it the password for the address without a user name. A portable
/// Conqueror (CONQUEROR_PORTABLE=1, docs/plans/m14-workspaces.md, section 4) saves no password: the Credential
/// Manager keeps its files in the profile of the user, not next to the program. The password stays in memory for this run.
pub fn save_credential(t: &Target, user: &str, secret: &str) -> std::io::Result<()> {
    if std::env::var_os("CONQUEROR_PORTABLE").is_some_and(|v| v == "1") {
        session_put(&user_key(t, user), user, secret);
        session_put(&t.key(), user, secret);
        return Ok(());
    }
    win::cred_write(&user_key(t, user), user, secret)?;
    win::cred_write(&t.key(), user, secret)
}

/// Removes the password of the URL's user (or of the last user, when the URL has no user name).
pub fn forget_credential(t: &Target) -> std::io::Result<()> {
    let last = read(&t.key()).map(|c| c.user);
    let user = t.user.clone().or_else(|| last.clone());
    if let Some(u) = &user {
        delete(&user_key(t, u))?;
    }
    if t.user.is_none() || last == user {
        delete(&t.key())?;
    }
    Ok(())
}

// ---- known host keys ------------------------------------------------------------------------------------------

fn known_hosts() -> PathBuf {
    data_dir("").join("known_hosts")
}

/// The trusted fingerprint of a location ("SHA256:..."), from lines "key fingerprint".
pub fn known_key(t: &Target) -> Option<String> {
    let text = std::fs::read_to_string(known_hosts()).ok()?;
    let key = t.key();
    text.lines().find_map(|l| {
        let (k, fp) = l.split_once(' ')?;
        (k == key).then(|| fp.trim().to_string())
    })
}

/// Trusts a fingerprint for a location, in place of the one it had.
pub fn trust_key(t: &Target, fingerprint: &str) -> Res<()> {
    if fingerprint.is_empty() || fingerprint.contains(['\n', '\r', ' ']) {
        return Err(RError::new(proto::E_PROTOCOL, "The fingerprint is not valid."));
    }
    let key = t.key();
    let old = std::fs::read_to_string(known_hosts()).unwrap_or_default();
    let mut lines: Vec<String> =
        old.lines().filter(|l| l.split_once(' ').map(|(k, _)| k) != Some(key.as_str())).map(String::from).collect();
    lines.push(format!("{key} {fingerprint}"));
    let tmp = known_hosts().with_extension("tmp");
    std::fs::write(&tmp, lines.join("\n") + "\n")?;
    std::fs::rename(tmp, known_hosts())?;
    Ok(())
}

// ---- the offline cache ----------------------------------------------------------------------------------------

fn cache_file(key: &str, path: &str) -> PathBuf {
    let h = Sha256::digest(format!("{key}\n{path}").as_bytes());
    data_dir("cache").join(hex::encode(&h[..16]))
}

pub fn cache_save(key: &str, path: &str, entries: &[Entry]) {
    let body = cache_bytes(entries);
    let f = cache_file(key, path);
    let tmp = f.with_extension("tmp");
    if std::fs::write(&tmp, body).is_ok() {
        let _ = std::fs::rename(tmp, f);
    }
}

pub fn cache_load(key: &str, path: &str) -> Option<Vec<Entry>> {
    cache_parse(&std::fs::read(cache_file(key, path)).ok()?)
}

/// One ENTRIES body. A folder with more entries than one page can hold has the length (u32) and the body of each page.
fn cache_bytes(entries: &[Entry]) -> Vec<u8> {
    let page = |e: &[Entry]| proto::write_reply(0, &proto::Reply::Entries { entries: e.to_vec(), more: false, offline: true });
    if entries.len() <= proto::PAGE {
        return page(entries);
    }
    entries.chunks(proto::PAGE).map(page).flat_map(|b| [(b.len() as u32).to_le_bytes().to_vec(), b].concat()).collect()
}

fn cache_parse(mut data: &[u8]) -> Option<Vec<Entry>> {
    let page = |b: &[u8]| match proto::parse_reply(b) {
        Ok((_, proto::Reply::Entries { entries, .. })) => Some(entries),
        _ => None,
    };
    if let Some(one) = page(data) {
        return Some(one);
    }
    let mut all = Vec::new();
    while !data.is_empty() {
        let (len, rest) = data.split_first_chunk::<4>()?;
        let (body, next) = rest.split_at_checked(u32::from_le_bytes(*len) as usize)?;
        all.extend(page(body)?);
        data = next;
    }
    (!all.is_empty()).then_some(all)
}

/// A location that could not connect: every call fails as offline, and listings come from the cache.
struct Offline;

#[async_trait]
impl Backend for Offline {
    fn caps(&self) -> u32 {
        proto::CAP_OFFLINE
    }
    async fn list(&self, _: &str) -> Res<Vec<Entry>> {
        Err(RError::offline("the location is offline"))
    }
    async fn stat(&self, _: &str) -> Res<Entry> {
        Err(RError::offline("the location is offline"))
    }
    async fn open_read(&self, _: &str, _: u64) -> Res<Reader> {
        Err(RError::offline("the location is offline"))
    }
    async fn put(&self, _: &str, _: &std::path::Path, _: u64) -> Res<()> {
        Err(RError::offline("the location is offline"))
    }
    async fn mkdir(&self, _: &str) -> Res<()> {
        Err(RError::offline("the location is offline"))
    }
    async fn remove(&self, _: &str, _: bool) -> Res<()> {
        Err(RError::offline("the location is offline"))
    }
    async fn rename(&self, _: &str, _: &str) -> Res<()> {
        Err(RError::offline("the location is offline"))
    }
}

async fn smb(t: &Target, cred: Option<&Cred>) -> Result<Loc, OpenErr> {
    let unc = format!(r"\\{}\{}", t.host, t.first.as_deref().unwrap_or(""));
    let (user, secret) = match cred {
        Some(c) => (Some(t.user_or(cred)), Some(c.secret.clone())),
        None => (t.user.clone(), None),
    };
    let u2 = unc.clone();
    let res = tokio::task::spawn_blocking(move || win::smb_connect(&u2, user.as_deref(), secret.as_deref()))
        .await
        .map_err(|e| OpenErr::Fail(RError::new(proto::E_INTERNAL, e.to_string())))?;
    match res {
        Ok(()) => Ok(Arc::new(backend::local::Local::new(PathBuf::from(unc)))),
        // ERROR_ACCESS_DENIED, ERROR_INVALID_PASSWORD, ERROR_LOGON_FAILURE, ERROR_BAD_USERNAME
        Err(e) if matches!(e.raw_os_error(), Some(5 | 86 | 1326 | 2202)) => Err(OpenErr::Auth { user: t.user_or(cred) }),
        // ERROR_SESSION_CREDENTIAL_CONFLICT: Windows has the share open with other credentials; use those.
        Err(e) if e.raw_os_error() == Some(1219) => Ok(Arc::new(backend::local::Local::new(PathBuf::from(unc)))),
        Err(e) => Err(OpenErr::Fail(RError::offline(e))),
    }
}

/// Connects a location. test_root: the folder that test:// opens (the C tests only); None refuses test://.
pub async fn open(t: &Target, test_root: Option<&PathBuf>) -> Result<(Loc, bool), OpenErr> {
    let cred = credential(t);
    let cred = cred.as_ref();
    let res: Result<Loc, OpenErr> = match t.scheme.as_str() {
        "sftp" => backend::sftp::open(t, cred, known_key(t)).await.map(|b| Arc::new(b) as Loc),
        "ftp" | "ftps" => backend::ftp::open(t, cred).await.map(|b| Arc::new(b) as Loc),
        "dav" | "davs" => backend::dav::open(t, cred).await.map(|b| Arc::new(b) as Loc),
        "s3" | "s3+http" => backend::s3::open(t, cred).await.map(|b| Arc::new(b) as Loc),
        "smb" => smb(t, cred).await,
        "adb" => backend::adb::open(t).await.map(|b| Arc::new(b) as Loc).map_err(OpenErr::Fail),
        "mtp" => backend::mtp::open(t).await.map(|b| Arc::new(b) as Loc).map_err(OpenErr::Fail),
        "test" => match test_root {
            Some(r) => Ok(Arc::new(backend::local::Local::new(r.clone())) as Loc),
            None => Err(OpenErr::Fail(RError::new(proto::E_BAD_URL, "Conqueror does not know this kind of address."))),
        },
        _ => Err(OpenErr::Fail(RError::new(proto::E_BAD_URL, "Conqueror does not know this kind of address."))),
    };
    match res {
        Ok(l) => Ok((l, false)),
        // Not reachable now, but listed before: open it offline with the cached listings.
        Err(OpenErr::Fail(e)) if e.code == proto::E_OFFLINE && cache_load(&t.key(), "/").is_some() => {
            Ok((Arc::new(Offline) as Loc, true))
        }
        Err(e) => Err(e),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cache_of_a_large_folder() {
        for n in [0, 3, proto::PAGE, proto::PAGE + 1, 2 * proto::PAGE + 7] {
            let v: Vec<Entry> = (0..n).map(|i| Entry { name: format!("ä{i}"), kind: 0, size: i as u64, mtime: 1, flags: 0 }).collect();
            assert_eq!(cache_parse(&cache_bytes(&v)).as_ref(), Some(&v), "{n}");
        }
        assert!(cache_parse(b"bad").is_none() && cache_parse(b"").is_none());
    }

    #[test]
    fn targets() {
        let t = Target::parse("sftp://me%40x@host.example:2222/home/me").unwrap();
        assert_eq!(t.user.as_deref(), Some("me@x"));
        assert_eq!(t.key(), "sftp://host.example:2222");
        assert_eq!(t.display(), "me@x@host.example:2222");
        let t = Target::parse("s3://minio.local:9000/my%20bucket/a/b?region=eu-west-1").unwrap();
        assert_eq!(t.first.as_deref(), Some("my bucket"));
        assert_eq!(t.region.as_deref(), Some("eu-west-1"));
        assert_eq!(t.authority(), "minio.local:9000");
        let t = Target::parse("webdavs://h/").unwrap();
        assert_eq!((t.scheme.as_str(), t.port), ("davs", 443));
        assert_eq!(t.authority(), "h");
        let t = Target::parse("sftp://[::1]/").unwrap();
        assert_eq!(t.host, "::1");
        assert_eq!(t.authority(), "[::1]");
        assert!(Target::parse("s3://h/").is_err());
        assert!(Target::parse("smb://h/..").is_err());
        assert!(Target::parse("gopher://h/").is_err());
        assert!(Target::parse("sftp:///x").is_err());
    }
}

/// The devices that are connected now, one line for each: the address, a tab and the name ("mtp://pixel-7/\tPixel 7").
/// Each line has one device; names have no tabs or line breaks.
pub async fn devices() -> String {
    let mut out = String::new();
    let clean = |s: &str| s.replace(['\t', '\r', '\n'], " ");
    let adb = backend::adb::devices().await;
    for (serial, model) in &adb {
        // A network device is "host:port"; the address keeps the two parts.
        out += &format!("adb://{}/\t{}\n", serial, clean(model));
    }
    if let Ok(mtp) = tokio::task::spawn_blocking(backend::mtp::devices).await {
        for (slug, name, _) in mtp {
            out += &format!("mtp://{}/\t{}\n", slug, clean(&name));
        }
    }
    out
}

#[cfg(test)]
mod device_tests {
    use super::*;

    #[test]
    fn passwords_of_this_run() {
        let t = Target::parse("sftp://ana@session.invalid/").unwrap();
        session_put(&user_key(&t, "ana"), "ana", "one");
        session_put(&t.key(), "ana", "one");
        assert_eq!(credential(&t).unwrap().secret, "one");
        assert_eq!(credential(&Target::parse("sftp://session.invalid/").unwrap()).unwrap().user, "ana");
        assert!(credential(&Target::parse("sftp://bo@session.invalid/").unwrap()).is_none());
        forget_credential(&t).unwrap();
        assert!(credential(&t).is_none());
    }

    #[test]
    fn device_addresses() {
        let t = Target::parse("adb://R58M123ABC/sdcard").unwrap();
        assert_eq!((t.scheme.as_str(), t.host.as_str(), t.port), ("adb", "R58M123ABC", 0));
        let t = Target::parse("adb://192.168.1.20:5555/").unwrap();
        assert_eq!((t.host.as_str(), t.port), ("192.168.1.20", 5555));
        assert_eq!(t.key(), "adb://192.168.1.20:5555");
        let t = Target::parse("s3://minio:9000/bucket").unwrap();
        assert_eq!(user_key(&t, "ana"), "s3://ana@minio:9000/bucket");
        let t = Target::parse("mtp://pixel-7/").unwrap();
        assert_eq!((t.scheme.as_str(), t.host.as_str()), ("mtp", "pixel-7"));
        assert!(Target::parse("mtp:///").is_err());
    }
}
