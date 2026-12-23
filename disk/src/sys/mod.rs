//! The calls of the system: an open disk with its identity, and the rights of this process.
#[cfg(target_os = "linux")]
mod linux;
#[cfg(target_os = "linux")]
pub use linux::*;
#[cfg(windows)]
mod win;
#[cfg(windows)]
pub use win::*;

/// The first difference between the disk of the request and the open disk.
fn differs(size: (u64, u64), serial: bool, model: bool) -> Result<(), crate::job::Fail> {
    let what = if size.0 != size.1 {
        "size"
    } else if !serial {
        "serial number"
    } else if !model {
        "model"
    } else {
        return Ok(());
    };
    Err(crate::job::Fail::new("identity", format!("This is not the disk of the request: the {what} is different.")))
}

/// The calls of the copy engine.
pub mod copy_types;
#[cfg(windows)]
#[path = "win_copy.rs"]
pub mod copy;
#[cfg(target_os = "linux")]
#[path = "linux_copy.rs"]
pub mod copy;
