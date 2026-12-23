//! The image of a restore as a disk that can only be read. Today only raw images (`.img`, `.dd`, `.raw`) work.
use std::sync::Arc;

use serde_json::Value;

use crate::dev::{read_bytes, Dev, FileDev};
use crate::job::Fail;

/// The disk inside an image object of disks-image-protocol.md.
///
/// PLUG-IN POINT: the readers of `src/image/` (cqimg, VHD, VHDX, VMDK, QCOW2) come here. Each one gives a `Dev` with the size and the
/// sector size of the source. All other code of the writer uses only that `Dev`.
pub fn image(object: &Value) -> Result<Arc<dyn Dev>, Fail> {
    let path = object["path"].as_str().filter(|p| !p.is_empty() && !p.contains('\0')).ok_or_else(|| Fail::protocol("The image has no path."))?;
    let format = object["format"].as_str().unwrap_or("");
    let ending = path.rsplit('.').next().unwrap_or_default().to_ascii_lowercase();
    let raw = format == "raw" || (format.is_empty() && matches!(ending.as_str(), "img" | "dd" | "raw"));
    if !raw || path.starts_with("\\\\.\\") || path.starts_with("/dev/") {
        return Err(Fail::unsupported("Conqueror can restore only raw images here."));
    }
    let probe = FileDev::open(path, 512)?;
    // a raw image does not tell its sector size: the header of a GPT is at sector 1
    let gpt_at = |at: u64| read_bytes(&probe, at, 8).is_ok_and(|b| b == b"EFI PART");
    let sector = if !gpt_at(512) && gpt_at(4096) { 4096 } else { 512 };
    if probe.size() == 0 || probe.size() % u64::from(sector) != 0 {
        return Err(Fail::new("damaged", "The image isn't a whole number of sectors."));
    }
    Ok(Arc::new(FileDev::open(path, sector)?))
}
