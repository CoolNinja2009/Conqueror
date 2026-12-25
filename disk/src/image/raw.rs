//! A raw image: the bytes of the disk, one after another.
use std::io;
use std::path::Path;

use serde_json::Value;

use super::{within, Image, Info, Src};
use crate::dev::Dev;
use crate::job::Fail;

pub struct Raw {
    src: Src,
    format: &'static str,
}

impl Raw {
    /// `format` is "raw" or "iso". An ISO file has sectors of 2048 bytes, but its readers take each offset.
    pub fn open(path: &Path, format: &'static str, direct: bool) -> Result<Raw, Fail> {
        let src = Src::open(path, direct)?;
        Ok(Raw { src, format })
    }
}

impl Dev for Raw {
    fn size(&self) -> u64 {
        self.src.size()
    }
    fn sector(&self) -> u32 {
        if self.format == "iso" { 2048 } else { 512 }
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.src.size())?;
        self.src.read(offset, buf)
    }
}

impl Image for Raw {
    fn info(&self) -> Info {
        Info { format: self.format, kind: "fixed", file_size: self.src.size(), parts: 1, meta: Value::Null, ..Default::default() }
    }
}
