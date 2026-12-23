//! Linux has no Windows Portable Devices. A phone shows its files through adb, or through the MTP mount of the desktop
//! (gvfs), which is a folder.

use crate::backend::{local::Local, RError};
use crate::open::Target;

pub async fn open(_: &Target) -> Result<Local, RError> {
    Err(RError::new(
        crate::proto::E_UNSUPPORTED,
        "Conqueror for Linux can't open an MTP device. Turn on USB debugging for an adb:// address, or mount the device with the system.",
    ))
}

pub fn devices() -> Vec<(String, String, String)> {
    Vec::new()
}
