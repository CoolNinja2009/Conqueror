//! The image of a restore as a disk that can only be read: all formats of `src/image/`.
use std::path::PathBuf;
use std::sync::Arc;

use serde_json::Value;
use zeroize::Zeroizing;

use crate::dev::Dev;
use crate::image::{self, Spec};
use crate::job::Fail;

/// The disk inside an image object of disks-image-protocol.md. It has the size and the sector size of the source.
pub fn image(object: &Value) -> Result<Arc<dyn Dev>, Fail> {
    let path = object["path"].as_str().filter(|p| !p.is_empty() && !p.contains('\0')).ok_or_else(|| Fail::protocol("The image has no path."))?;
    if path.starts_with("\\\\.\\") || path.starts_with("/dev/") {
        return Err(Fail::protocol("An image is a file, not a device."));
    }
    let spec = Spec {
        path: PathBuf::from(path),
        format: object["format"].as_str().map(str::to_string),
        password: object["password"].as_str().map(|p| Zeroizing::new(p.to_string())),
    };
    let format = spec.format.clone().map_or_else(|| image::detect(&spec.path), |f| image::format_name(&f))?;
    // a read back in a packed file can take very long, and such an image can have parts without data
    if matches!(format, "partclone" | "clonezilla" | "ewf" | "vdi") {
        return Err(Fail::unsupported("Conqueror can't restore this format directly. Convert it to a Conqueror image first."));
    }
    let dev: Arc<dyn Dev> = Arc::from(image::open(&spec, false)? as Box<dyn Dev>);
    if dev.size() == 0 || dev.size() % u64::from(dev.sector().max(1)) != 0 {
        return Err(Fail::new("damaged", "The image isn't a whole number of sectors."));
    }
    Ok(dev)
}
