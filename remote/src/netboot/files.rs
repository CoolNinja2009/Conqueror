//! The files that the servers give. The list is fixed at the start: a request names an entry of it, never a path on
//! the disk, so no request can read an other file.

use std::io::{self, SeekFrom};
use std::path::PathBuf;
use std::sync::Arc;

use tokio::io::{AsyncReadExt, AsyncSeekExt};

use super::fat::Ranges;

#[derive(Clone)]
pub enum VFile {
    Bytes(Arc<Vec<u8>>),
    Ranges { path: Arc<PathBuf>, ranges: Arc<Ranges>, size: u64 },
}

impl VFile {
    pub fn whole(path: PathBuf, size: u64) -> VFile {
        VFile::Ranges { path: Arc::new(path), ranges: Arc::new(if size == 0 { vec![] } else { vec![(0, size)] }), size }
    }

    pub fn size(&self) -> u64 {
        match self {
            VFile::Bytes(b) => b.len() as u64,
            VFile::Ranges { size, .. } => *size,
        }
    }

    pub async fn open(&self) -> io::Result<VRead> {
        let file = match self {
            VFile::Bytes(_) => None,
            // Each transfer has its own handle: the read position is its own.
            VFile::Ranges { path, .. } => Some(tokio::fs::File::open(path.as_path()).await?),
        };
        Ok(VRead { what: self.clone(), file })
    }
}

pub struct VRead {
    what: VFile,
    file: Option<tokio::fs::File>,
}

impl VRead {
    /// Fills `buf` from `offset`. Less than the whole buffer only at the end of the file.
    pub async fn read(&mut self, offset: u64, buf: &mut [u8]) -> io::Result<usize> {
        match &self.what {
            VFile::Bytes(b) => {
                let from = (offset.min(b.len() as u64)) as usize;
                let n = buf.len().min(b.len() - from);
                buf[..n].copy_from_slice(&b[from..from + n]);
                Ok(n)
            }
            VFile::Ranges { ranges, .. } => {
                let file = self.file.as_mut().ok_or_else(|| io::Error::from(io::ErrorKind::NotFound))?;
                let (mut done, mut begin) = (0usize, 0u64);
                for &(at, len) in ranges.iter() {
                    let want = offset + done as u64;
                    if done < buf.len() && want < begin + len {
                        let skip = want - begin;
                        let n = ((len - skip).min((buf.len() - done) as u64)) as usize;
                        file.seek(SeekFrom::Start(at + skip)).await?;
                        file.read_exact(&mut buf[done..done + n]).await?;
                        done += n;
                    }
                    begin += len;
                }
                Ok(done)
            }
        }
    }
}

/// The key of a request: no first slash, "\" as "/", without case.
pub fn key(name: &str) -> String {
    name.replace('\\', "/").trim_start_matches('/').to_ascii_lowercase()
}
