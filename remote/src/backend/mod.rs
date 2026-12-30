//! The backend interface: one implementation for each kind of location. A backend declares what it supports with
//! capability bits (proto::CAP_*); the app hides or disables the rest, so an operation does not fail midway.

use std::path::Path;
use std::pin::Pin;
use std::sync::Arc;

use async_trait::async_trait;
use tokio::io::AsyncRead;

use crate::proto::{self, Entry};

pub mod adb;
pub mod dav;
pub mod ftp;
pub mod local;
#[cfg(windows)]
pub mod mtp;
#[cfg(unix)]
#[path = "mtp_none.rs"]
pub mod mtp;
pub mod s3;
pub mod sftp;

/// An error with a protocol code (proto::E_*) and a short message for the user.
#[derive(Debug, Clone)]
pub struct RError {
    pub code: u16,
    pub message: String,
}

impl RError {
    pub fn new(code: u16, message: impl Into<String>) -> Self {
        RError { code, message: message.into() }
    }
    pub fn not_found() -> Self {
        Self::new(proto::E_NOT_FOUND, "The item doesn't exist.")
    }
    pub fn unsupported() -> Self {
        Self::new(proto::E_UNSUPPORTED, "This location doesn't support this operation.")
    }
    pub fn offline(e: impl std::fmt::Display) -> Self {
        Self::new(proto::E_OFFLINE, format!("The connection failed: {e}"))
    }
}

impl From<std::io::Error> for RError {
    fn from(e: std::io::Error) -> Self {
        use std::io::ErrorKind::*;
        let code = match e.kind() {
            NotFound => proto::E_NOT_FOUND,
            PermissionDenied => proto::E_DENIED,
            AlreadyExists => proto::E_EXISTS,
            ConnectionRefused | ConnectionReset | ConnectionAborted | NotConnected | TimedOut | BrokenPipe
            | UnexpectedEof | HostUnreachable | NetworkUnreachable | NetworkDown => proto::E_OFFLINE,
            _ => proto::E_INTERNAL,
        };
        RError::new(code, e.to_string())
    }
}

pub type Res<T> = Result<T, RError>;
pub type Reader = Pin<Box<dyn AsyncRead + Send>>;

#[async_trait]
pub trait Backend: Send + Sync {
    fn caps(&self) -> u32;
    /// The folder that a URL without a path opens (the home folder on SFTP).
    fn home(&self) -> String {
        "/".into()
    }
    /// The name that the app shows for the location, when it is better than the address ("Pixel 7").
    fn name(&self) -> Option<String> {
        None
    }
    async fn list(&self, path: &str) -> Res<Vec<Entry>>;
    async fn stat(&self, path: &str) -> Res<Entry>;
    /// A reader of the file from offset to its end.
    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader>;
    /// Uploads a local file (the staged upload) to path, in place of any file there. A backend writes to a
    /// temporary name and renames it where it can, so a failed upload leaves the old file as it was.
    async fn put(&self, path: &str, src: &Path, size: u64) -> Res<()>;
    async fn mkdir(&self, path: &str) -> Res<()>;
    /// Removes a file, or an empty folder.
    async fn remove(&self, path: &str, is_dir: bool) -> Res<()>;
    async fn rename(&self, from: &str, to: &str) -> Res<()>;
    /// True for a link to another item, when `stat` or `list` shows it as that item.
    async fn is_link(&self, _path: &str) -> bool {
        false
    }
    /// Removes a folder and everything in it, for backends where that is one call.
    async fn remove_tree(&self, _path: &str) -> Option<Res<()>> {
        None
    }
}

pub type Loc = Arc<dyn Backend>;

/// Removes path; with recursive, a folder and everything below it, the deepest items first. Of a link only the link goes,
/// never the items in the folder that it points to.
pub async fn delete(b: &dyn Backend, path: &str, recursive: bool) -> Res<()> {
    if b.is_link(path).await {
        return b.remove(path, false).await;
    }
    let e = b.stat(path).await?;
    if e.kind != proto::KIND_DIR {
        return b.remove(path, false).await;
    }
    if recursive {
        if let Some(r) = b.remove_tree(path).await {
            return r;
        }
        // A stack of folders, not recursion: a deep tree can not overflow the stack.
        let mut todo = vec![(path.to_string(), false)];
        while let Some((dir, listed)) = todo.pop() {
            if listed {
                b.remove(&dir, true).await?;
                continue;
            }
            todo.push((dir.clone(), true));
            for child in b.list(&dir).await? {
                let p = join(&dir, &child.name);
                if child.kind == proto::KIND_DIR && !b.is_link(&p).await {
                    todo.push((p, false));
                } else {
                    b.remove(&p, false).await?;
                }
            }
        }
        return Ok(());
    }
    b.remove(path, true).await
}

/// "/a" + "b" -> "/a/b".
pub fn join(dir: &str, name: &str) -> String {
    if dir == "/" {
        format!("/{name}")
    } else {
        format!("{dir}/{name}")
    }
}

/// A name from a server becomes an entry only when it is one path part: not empty, ".", ".." and without "/",
/// "\" or NUL. Other names could make the app's path point somewhere else.
pub fn good_name(name: &str) -> bool {
    !name.is_empty() && name != "." && name != ".." && !name.contains(['/', '\\', '\0'])
}

/// The time in milliseconds since 1970 (0 when before it or not known).
pub fn ms(t: std::time::SystemTime) -> i64 {
    t.duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0)
}

/// A TLS client configuration that checks certificates with the Windows certificate store.
pub fn tls_config() -> Res<rustls::ClientConfig> {
    use rustls_platform_verifier::BuilderVerifierExt;
    // ring, not aws-lc-rs: no second crypto library with a long C build. ring has no post-quantum key exchange.
    #[allow(deprecated)]
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    rustls::ClientConfig::builder_with_provider(provider)
        .with_safe_default_protocol_versions()
        .map_err(|e| RError::new(proto::E_INTERNAL, e.to_string()))?
        .with_platform_verifier()
        .map(|b| b.with_no_client_auth())
        .map_err(|e| RError::new(proto::E_INTERNAL, e.to_string()))
}

/// The text of an XML entity or character reference ("amp" -> "&", "#228" -> "ä"); "" for others. quick-xml gives
/// references as events of their own.
pub fn xml_ref(r: &quick_xml::events::BytesRef) -> String {
    if let Ok(Some(c)) = r.resolve_char_ref() {
        return c.to_string();
    }
    match r.xml10_content().as_ref() {
        "amp" => "&",
        "lt" => "<",
        "gt" => ">",
        "quot" => "\"",
        "apos" => "'",
        _ => "",
    }
    .to_string()
}
