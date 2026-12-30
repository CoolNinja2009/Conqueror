//! FTP and FTPS with explicit TLS (suppaftp). One control connection does listings and changes; each download
//! opens a connection of its own, so a long download does not stop browsing.

use std::path::Path;
use std::str::FromStr;
use std::sync::Arc;
use std::time::{Duration, Instant};

use async_trait::async_trait;
use suppaftp::list::File as FtpFile;
use suppaftp::tokio::{AsyncRustlsConnector, AsyncRustlsFtpStream};
use suppaftp::types::FileType;
use suppaftp::{FtpError, Status};
use tokio::sync::{MappedMutexGuard, Mutex, MutexGuard};

use super::{good_name, tls_config, Backend, RError, Reader, Res};
use crate::open::{Cred, OpenErr, Target};
use crate::proto::{self, Entry};

pub struct Ftp {
    target: Target,
    user: String,
    secret: String,
    /// The connection, and when it was last used.
    control: Mutex<(AsyncRustlsFtpStream, Instant)>,
}

/// Servers close a connection that is idle for some minutes. After this time, NOOP tests it before the next command.
const IDLE: Duration = Duration::from_secs(if cfg!(test) { 0 } else { 15 });

fn err(e: FtpError) -> RError {
    match e {
        FtpError::ConnectionError(e) => RError::offline(e),
        FtpError::SecureError(m) => RError::new(proto::E_OFFLINE, format!("The secure connection failed: {m}")),
        FtpError::UnexpectedResponse(r) => {
            let text = String::from_utf8_lossy(&r.body).trim().to_string();
            match r.status {
                Status::FileUnavailable => RError::new(proto::E_NOT_FOUND, text),
                Status::NotLoggedIn => RError::new(proto::E_AUTH, text),
                Status::BadFilename => RError::new(proto::E_DENIED, text),
                _ => RError::new(proto::E_INTERNAL, text),
            }
        }
        other => RError::new(proto::E_INTERNAL, other.to_string()),
    }
}

async fn connect(t: &Target, user: &str, secret: &str) -> Result<AsyncRustlsFtpStream, OpenErr> {
    let fail = |e: FtpError| OpenErr::Fail(err(e));
    let addr = (t.host.as_str(), t.port);
    let s = tokio::time::timeout(std::time::Duration::from_secs(20), AsyncRustlsFtpStream::connect(addr))
        .await
        .map_err(|_| OpenErr::Fail(RError::offline("the server did not answer")))?;
    let mut s = s.map_err(fail)?;
    if t.scheme == "ftps" {
        let config = tls_config().map_err(OpenErr::Fail)?;
        let tls = tokio_rustls::TlsConnector::from(Arc::new(config));
        s = s.into_secure(AsyncRustlsConnector::from(tls), &t.host).await.map_err(fail)?;
    }
    match s.login(user, secret).await {
        Ok(()) => {}
        Err(FtpError::UnexpectedResponse(r)) if r.status == Status::NotLoggedIn => {
            return Err(OpenErr::Auth { user: user.to_string() })
        }
        Err(e) => return Err(fail(e)),
    }
    s.transfer_type(FileType::Binary).await.map_err(fail)?;
    Ok(s)
}

pub async fn open(t: &Target, cred: Option<&Cred>) -> Result<Ftp, OpenErr> {
    // No saved password and no user in the URL: try anonymous access first.
    let (user, secret) = match cred {
        Some(c) => (t.user_or(cred), c.secret.clone()),
        None if t.user.is_none() => ("anonymous".to_string(), "anonymous@".to_string()),
        None => return Err(OpenErr::Auth { user: t.user_or(None) }),
    };
    let control = connect(t, &user, &secret).await?;
    Ok(Ftp { target: t.clone(), user, secret, control: Mutex::new((control, Instant::now())) })
}

fn entry(f: &FtpFile) -> Entry {
    let name = f.name().to_string();
    Entry {
        kind: if f.is_directory() {
            proto::KIND_DIR
        } else if f.is_symlink() {
            proto::KIND_LINK
        } else {
            proto::KIND_FILE
        },
        size: if f.is_directory() { 0 } else { f.size() as u64 },
        mtime: super::ms(f.modified()),
        flags: if name.starts_with('.') { proto::F_HIDDEN } else { 0 },
        name,
    }
}

/// A download: its own connection and the data stream on it.
struct Download {
    stream: suppaftp::tokio::TransferStream<suppaftp::tokio::AsyncRustlsStream>,
    _control: AsyncRustlsFtpStream,
}

impl tokio::io::AsyncRead for Download {
    fn poll_read(
        mut self: std::pin::Pin<&mut Self>,
        cx: &mut std::task::Context<'_>,
        buf: &mut tokio::io::ReadBuf<'_>,
    ) -> std::task::Poll<std::io::Result<()>> {
        std::pin::Pin::new(&mut self.stream).poll_read(cx, buf)
    }
}

impl Ftp {
    /// The control connection for the next command. One that the server closed is made again.
    async fn control(&self) -> Res<MappedMutexGuard<'_, AsyncRustlsFtpStream>> {
        let mut c = self.control.lock().await;
        if c.1.elapsed() >= IDLE && !tokio::time::timeout(Duration::from_secs(10), c.0.noop()).await.is_ok_and(|r| r.is_ok()) {
            c.0 = connect(&self.target, &self.user, &self.secret).await.map_err(OpenErr::into_error)?;
        }
        c.1 = Instant::now();
        Ok(MutexGuard::map(c, |c| &mut c.0))
    }

    async fn list_raw(&self, path: &str) -> Res<Vec<FtpFile>> {
        let mut c = self.control().await?;
        // MLSD gives exact sizes and times; servers without it get LIST, in the Unix or the DOS form.
        let (lines, mlsd) = match c.mlsd(Some(path)).await {
            Ok(l) => (l, true),
            Err(FtpError::UnexpectedResponse(_)) => (c.list(Some(path)).await.map_err(err)?, false),
            Err(e) => return Err(err(e)),
        };
        Ok(lines
            .iter()
            .filter_map(|l| if mlsd { suppaftp::list::ListParser::parse_mlsd(l).ok() } else { FtpFile::from_str(l).ok() })
            .filter(|f| good_name(f.name()))
            .collect())
    }
}

#[async_trait]
impl Backend for Ftp {
    fn caps(&self) -> u32 {
        proto::CAP_READ
            | proto::CAP_WRITE
            | proto::CAP_MKDIR
            | proto::CAP_DELETE
            | proto::CAP_RENAME
            | proto::CAP_READ_RANGE
            | proto::CAP_MTIME
    }

    async fn list(&self, path: &str) -> Res<Vec<Entry>> {
        Ok(self.list_raw(path).await?.iter().map(entry).collect())
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        if path == "/" {
            return Ok(Entry { name: String::new(), kind: proto::KIND_DIR, size: 0, mtime: 0, flags: 0 });
        }
        let name = proto::file_name(path);
        self.list_raw(proto::parent(path))
            .await?
            .iter()
            .find(|f| f.name() == name)
            .map(entry)
            .ok_or_else(RError::not_found)
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let mut c = connect(&self.target, &self.user, &self.secret).await.map_err(OpenErr::into_error)?;
        if offset > 0 {
            c.resume_transfer(offset as usize).await.map_err(err)?;
        }
        let stream = c.retr_as_stream(path).await.map_err(err)?;
        Ok(Box::pin(Download { stream, _control: c }))
    }

    async fn put(&self, path: &str, src: &Path, _size: u64) -> Res<()> {
        let tmp = format!("{path}.conqpart");
        let mut local = tokio::fs::File::open(src).await?;
        let mut c = self.control().await?;
        if let Err(e) = c.put_file(tmp.as_str(), &mut local).await {
            let _ = c.rm(tmp.as_str()).await;
            return Err(err(e));
        }
        let gone = c.rm(path).await.is_ok(); // FTP's RNTO does not replace a file on every server
        if let Err(e) = c.rename(tmp.as_str(), path).await {
            if !gone {   // without the old file, the temporary one is the only copy there
                let _ = c.rm(tmp.as_str()).await;
            }
            return Err(err(e));
        }
        Ok(())
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        self.control().await?.mkdir(path).await.map_err(err)
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        let mut c = self.control().await?;
        if is_dir { c.rmdir(path).await } else { c.rm(path).await }.map_err(err)
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        if self.stat(to).await.is_ok() {
            return Err(RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        self.control().await?.rename(from, to).await.map_err(err)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};

    /// A server that closes each connection after one change, as others do when it is idle.
    #[tokio::test]
    async fn connects_again() {
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let t = Target::parse(&format!("ftp://127.0.0.1:{}/", l.local_addr().unwrap().port())).unwrap();
        tokio::spawn(async move {
            while let Ok((s, _)) = l.accept().await {
                let mut s = BufReader::new(s);
                s.write_all(b"220 hello\r\n").await.unwrap();
                let mut line = String::new();
                while !line.starts_with("MKD") {
                    line.clear();
                    if s.read_line(&mut line).await.unwrap_or(0) == 0 {
                        break;
                    }
                    let r: &[u8] = match &line[..4] {
                        "USER" => b"331 password\r\n",
                        "PASS" => b"230 in\r\n",
                        "MKD " => b"257 \"/x\" made\r\n",
                        _ => b"200 ok\r\n",
                    };
                    s.write_all(r).await.unwrap();
                }
            }
        });
        let f = open(&t, None).await.unwrap_or_else(|_| panic!("no connection"));
        f.mkdir("/a").await.unwrap();
        f.mkdir("/b").await.unwrap();
    }
}
