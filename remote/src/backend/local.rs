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
        let copied = tokio::fs::copy(src, &tmp).await;
        if let Err(e) = match copied {
            Ok(_) => tokio::fs::rename(&tmp, &dst).await,
            Err(e) => Err(e),   // for example a full drive: no part stays
        } {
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
        // Windows removes a link to a folder as an empty folder.
        let is_dir = is_dir || (cfg!(windows) && self.is_link(path).await && p.is_dir());
        Ok(if is_dir { tokio::fs::remove_dir(p).await? } else { tokio::fs::remove_file(p).await? })
    }

    async fn is_link(&self, path: &str) -> bool {
        tokio::fs::symlink_metadata(self.real(path)).await.is_ok_and(|m| m.is_symlink())
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        // A change of capital letters only: on Windows, the new name is the item itself.
        let same = cfg!(windows) && from.to_lowercase() == to.to_lowercase();
        let to = self.real(to);
        // Rust and NTFS do not agree on all letters, and a folder can tell capital letters apart: then the other item stays.
        let same = same && std::fs::canonicalize(self.real(from)).is_ok_and(|f| std::fs::canonicalize(&to).is_ok_and(|t| f == t));
        if !same && tokio::fs::symlink_metadata(&to).await.is_ok() {
            return Err(super::RError::new(proto::E_EXISTS, "An item with this name already exists."));
        }
        Ok(tokio::fs::rename(self.real(from), to).await?)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn link(to: &Path, at: &Path) {
        #[cfg(unix)]
        std::os::unix::fs::symlink(to, at).unwrap();
        #[cfg(windows)]
        assert!(std::process::Command::new("cmd").args(["/C", "mklink", "/J"]).args([at, to]).output().unwrap().status.success());
    }

    #[tokio::test]
    async fn delete_keeps_what_a_link_points_to() {
        let d = std::env::temp_dir().join(format!("conq-local-{}", std::process::id()));
        for n in ["keep", "tree/sub"] {
            std::fs::create_dir_all(d.join(n)).unwrap();
        }
        std::fs::write(d.join("keep/a.txt"), b"x").unwrap();
        link(&d.join("keep"), &d.join("link"));
        link(&d.join("keep"), &d.join("tree").join("link"));
        let b = Local::new(d.clone());
        super::super::delete(&b, "/link", true).await.unwrap();
        super::super::delete(&b, "/tree", true).await.unwrap();
        assert!(!d.join("link").exists() && !d.join("tree").exists() && d.join("keep/a.txt").exists());
        // Only the capital letters change.
        b.rename("/keep/a.txt", "/keep/A.txt").await.unwrap();
        assert_eq!(b.list("/keep").await.unwrap()[0].name, "A.txt");
        std::fs::write(d.join("keep/b.txt"), b"x").unwrap();
        assert_eq!(b.rename("/keep/b.txt", "/keep/A.txt").await.unwrap_err().code, proto::E_EXISTS);
        std::fs::remove_dir_all(&d).unwrap();
    }
}
