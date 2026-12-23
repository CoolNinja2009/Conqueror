//! A folder of this machine as a location: SMB shares that have no drive letter (\\server\share, connected with
//! WNetAddConnection2 first), and the test root (--test-root) that the C tests use.

use std::path::{Path, PathBuf};

use async_trait::async_trait;
use tokio::io::AsyncSeekExt;

use super::{ms, Backend, Reader, Res};
use crate::proto::{self, Entry};

pub struct Local {
    root: PathBuf,
}

impl Local {
    pub fn new(root: PathBuf) -> Self {
        Local { root }
    }
    fn real(&self, path: &str) -> PathBuf {
        // The path is checked (proto::check_path): no "..", so it stays below the root.
        let mut p = self.root.clone();
        for part in path.split('/').filter(|s| !s.is_empty()) {
            p.push(part);
        }
        p
    }
}

fn entry(name: String, md: &std::fs::Metadata) -> Entry {
    let mut flags = 0;
    if md.permissions().readonly() {
        flags |= proto::F_READONLY;
    }
    #[cfg(windows)]
    let hidden = std::os::windows::fs::MetadataExt::file_attributes(md) & 2 != 0;
    #[cfg(unix)]
    let hidden = name.starts_with('.');
    if hidden {
        flags |= proto::F_HIDDEN;
    }
    Entry {
        name,
        kind: if md.is_dir() { proto::KIND_DIR } else { proto::KIND_FILE },
        size: if md.is_dir() { 0 } else { md.len() },
        mtime: md.modified().map(ms).unwrap_or(0),
        flags,
    }
}

#[async_trait]
impl Backend for Local {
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
        let mut rd = tokio::fs::read_dir(self.real(path)).await?;
        let mut out = Vec::new();
        while let Some(d) = rd.next_entry().await? {
            let Ok(name) = d.file_name().into_string() else { continue };
            if let Ok(md) = d.metadata().await {
                out.push(entry(name, &md));
            }
        }
        Ok(out)
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        let md = tokio::fs::metadata(self.real(path)).await?;
        Ok(entry(proto::file_name(path).to_string(), &md))
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let mut f = tokio::fs::File::open(self.real(path)).await?;
        f.seek(std::io::SeekFrom::Start(offset)).await?;
        Ok(Box::pin(f))
    }

    async fn put(&self, path: &str, src: &Path, _size: u64) -> Res<()> {
        let dst = self.real(path);
        let tmp = dst.with_file_name(format!("{}.conqpart", proto::file_name(path)));
        tokio::fs::copy(src, &tmp).await?;
        if let Err(e) = tokio::fs::rename(&tmp, &dst).await {
            let _ = tokio::fs::remove_file(&tmp).await;
            return Err(e.into());
        }
        Ok(())
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        Ok(tokio::fs::create_dir(self.real(path)).await?)
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        let p = self.real(path);
        Ok(if is_dir { tokio::fs::remove_dir(p).await? } else { tokio::fs::remove_file(p).await? })
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        let to = self.real(to);
        if tokio::fs::symlink_metadata(&to).await.is_ok() {
            return Err(super::RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        Ok(tokio::fs::rename(self.real(from), to).await?)
    }
}
