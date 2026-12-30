//! SFTP over SSH (russh and russh-sftp). The host key must be in known_hosts (open.rs); an unknown or changed
//! key stops the connection, and the app asks the user. Authentication: the saved password, else the user's key
//! files without a passphrase (~/.ssh/id_ed25519, id_ecdsa, id_rsa).

use std::path::Path;
use std::sync::{Arc, Mutex};

use async_trait::async_trait;
use russh::client;
use russh::keys::{HashAlg, PrivateKeyWithHashAlg};
use russh_sftp::client::SftpSession;
use russh_sftp::protocol::{FileAttributes, OpenFlags, StatusCode};
use tokio::io::{AsyncSeekExt, AsyncWriteExt};

use super::{good_name, Backend, RError, Reader, Res};
use crate::open::{Cred, OpenErr, Target};
use crate::proto::{self, Entry};

pub struct Sftp {
    sftp: SftpSession,
    home: String,
    _ssh: client::Handle<Keys>,
}

/// The russh handler: accepts the server's key only when it is the known one, and keeps what it saw.
pub struct Keys {
    known: Option<String>,
    seen: Arc<Mutex<Option<String>>>,
}

impl client::Handler for Keys {
    type Error = russh::Error;

    async fn check_server_key(&mut self, key: &russh::keys::PublicKeyOrCertificate) -> Result<bool, Self::Error> {
        let fp = match key {
            russh::keys::PublicKeyOrCertificate::PublicKey { key, .. } => key.fingerprint(HashAlg::Sha256).to_string(),
            // Certificates need a trusted authority, which Conqueror does not keep: refuse them.
            russh::keys::PublicKeyOrCertificate::Certificate(_) => return Ok(false),
        };
        let ok = self.known.as_deref() == Some(fp.as_str());
        *self.seen.lock().unwrap() = Some(fp);
        Ok(ok)
    }
}

fn err(e: russh_sftp::client::error::Error) -> RError {
    use russh_sftp::client::error::Error as E;
    match e {
        E::Status(s) => match s.status_code {
            StatusCode::NoSuchFile => RError::not_found(),
            StatusCode::PermissionDenied => RError::new(proto::E_DENIED, s.error_message),
            StatusCode::NoConnection | StatusCode::ConnectionLost => RError::offline(s.error_message),
            StatusCode::OpUnsupported => RError::unsupported(),
            _ => RError::new(proto::E_INTERNAL, s.error_message),
        },
        E::Timeout => RError::offline("the server did not answer"),
        E::IO(m) => RError::offline(m),
        other => RError::new(proto::E_INTERNAL, other.to_string()),
    }
}

fn entry(name: String, a: &FileAttributes) -> Entry {
    let mut flags = 0;
    if name.starts_with('.') {
        flags |= proto::F_HIDDEN;
    }
    Entry {
        name,
        kind: if a.is_dir() {
            proto::KIND_DIR
        } else if a.is_symlink() {
            proto::KIND_LINK
        } else {
            proto::KIND_FILE
        },
        size: if a.is_dir() { 0 } else { a.size.unwrap_or(0) },
        mtime: a.mtime.map(|t| t as i64 * 1000).unwrap_or(0),
        flags,
    }
}

async fn key_files(ssh: &mut client::Handle<Keys>, user: &str) -> bool {
    let Some(home) = std::env::home_dir() else { return false };
    let hash = ssh.best_supported_rsa_hash().await.ok().flatten().flatten();
    for name in ["id_ed25519", "id_ecdsa", "id_rsa"] {
        let p = Path::new(&home).join(".ssh").join(name);
        let Ok(key) = russh::keys::load_secret_key(&p, None) else { continue };
        let key = PrivateKeyWithHashAlg::new(Arc::new(key), hash);
        if let Ok(r) = ssh.authenticate_publickey(user, key).await {
            if r.success() {
                return true;
            }
        }
    }
    false
}

pub async fn open(t: &Target, cred: Option<&Cred>, known: Option<String>) -> Result<Sftp, OpenErr> {
    let seen = Arc::new(Mutex::new(None));
    let config = Arc::new(client::Config {
        inactivity_timeout: Some(std::time::Duration::from_secs(600)),
        keepalive_interval: Some(std::time::Duration::from_secs(30)),
        ..Default::default()
    });
    let handler = Keys { known: known.clone(), seen: seen.clone() };
    let addr = (t.host.as_str(), t.port);
    let connect = client::connect(config, addr, handler);
    let mut ssh = match tokio::time::timeout(std::time::Duration::from_secs(20), connect).await {
        Ok(Ok(h)) => h,
        Ok(Err(e)) => {
            if let Some(fp) = seen.lock().unwrap().clone() {
                if known.as_deref() != Some(fp.as_str()) {
                    return Err(OpenErr::HostKey { fingerprint: fp, changed: known.is_some() });
                }
            }
            return Err(OpenErr::Fail(RError::offline(e)));
        }
        Err(_) => return Err(OpenErr::Fail(RError::offline("the server did not answer"))),
    };
    let user = t.user_or(cred);
    let mut ok = false;
    if let Some(c) = cred {
        ok = ssh
            .authenticate_password(user.clone(), c.secret.clone())
            .await
            .map(|r| r.success())
            .map_err(|e| OpenErr::Fail(RError::offline(e)))?;
    }
    if !ok && cred.is_none() {
        ok = key_files(&mut ssh, &user).await;
    }
    if !ok {
        return Err(OpenErr::Auth { user });
    }
    let channel = ssh.channel_open_session().await.map_err(|e| OpenErr::Fail(RError::offline(e)))?;
    channel.request_subsystem(true, "sftp").await.map_err(|e| OpenErr::Fail(RError::offline(e)))?;
    let sftp = SftpSession::new(channel.into_stream()).await.map_err(|e| OpenErr::Fail(err(e)))?;
    let home = sftp.canonicalize(".").await.map(|s| s.to_string()).unwrap_or_else(|_| "/".into());
    let home = if proto::check_path(&home) { home } else { "/".into() };
    Ok(Sftp { sftp, home, _ssh: ssh })
}

#[async_trait]
impl Backend for Sftp {
    fn caps(&self) -> u32 {
        proto::CAP_READ
            | proto::CAP_WRITE
            | proto::CAP_MKDIR
            | proto::CAP_DELETE
            | proto::CAP_RENAME
            | proto::CAP_READ_RANGE
            | proto::CAP_MTIME
    }

    fn home(&self) -> String {
        self.home.clone()
    }

    async fn list(&self, path: &str) -> Res<Vec<Entry>> {
        let rd = self.sftp.read_dir(path).await.map_err(err)?;
        let mut out: Vec<Entry> = rd
            .filter_map(|d| {
                let name = d.file_name().to_string();
                good_name(&name).then(|| entry(name, &d.metadata()))
            })
            .collect();
        // A link shows as what it points to (a folder opens as a folder); a broken link stays a link.
        for e in out.iter_mut().filter(|e| e.kind == proto::KIND_LINK) {
            if let Ok(a) = self.sftp.metadata(super::join(path, &e.name)).await {
                let flags = e.flags;
                *e = entry(std::mem::take(&mut e.name), &a);
                e.flags |= flags;
            }
        }
        Ok(out)
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        let a = self.sftp.metadata(path).await.map_err(err)?;
        Ok(entry(proto::file_name(path).to_string(), &a))
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let mut f = self.sftp.open(path).await.map_err(err)?;
        if offset > 0 {
            f.seek(std::io::SeekFrom::Start(offset)).await?;
        }
        Ok(Box::pin(f))
    }

    async fn put(&self, path: &str, src: &Path, _size: u64) -> Res<()> {
        let tmp = format!("{path}.conqpart");
        let flags = OpenFlags::WRITE | OpenFlags::CREATE | OpenFlags::TRUNCATE;
        let mut f = self.sftp.open_with_flags(tmp.as_str(), flags).await.map_err(err)?;
        let mut local = tokio::fs::File::open(src).await?;
        let copied = async {
            tokio::io::copy(&mut local, &mut f).await?;
            f.shutdown().await
        }
        .await;
        drop(f);
        if let Err(e) = copied {
            let _ = self.sftp.remove_file(tmp.as_str()).await;
            return Err(e.into());
        }
        // The new file takes the place of the old one: POSIX rename where the server has it, else remove and rename.
        if self.sftp.posix_rename(tmp.as_str(), path).await.is_err() {
            let gone = self.sftp.remove_file(path).await.is_ok();
            if let Err(e) = self.sftp.rename(tmp.as_str(), path).await {
                if !gone {   // without the old file, the temporary one is the only copy there
                    let _ = self.sftp.remove_file(tmp.as_str()).await;
                }
                return Err(err(e));
            }
        }
        Ok(())
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        self.sftp.create_dir(path).await.map_err(err)
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        if is_dir {
            self.sftp.remove_dir(path).await.map_err(err)
        } else {
            self.sftp.remove_file(path).await.map_err(err)
        }
    }

    async fn is_link(&self, path: &str) -> bool {
        self.sftp.symlink_metadata(path).await.is_ok_and(|a| a.is_symlink())
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        if self.sftp.try_exists(to).await.map_err(err)? {
            return Err(RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        self.sftp.rename(from, to).await.map_err(err)
    }
}
