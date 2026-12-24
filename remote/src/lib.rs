//! ConquerorRemote: remote locations for Conqueror, in a process of their own (PRODUCT_SPEC.md, "Implementation
//! and dependencies"). This process alone opens sockets, parses data from other machines and holds credentials.
//! `unsafe` is denied everywhere except the system modules `win` (win.rs on Windows, unix.rs on Linux) and `win_net`.
#![deny(unsafe_code)]

pub mod backend;
pub mod dl;
pub mod netboot;
pub mod net;
pub mod open;
pub mod proto;
pub mod server;
#[allow(unsafe_code)]
#[cfg_attr(unix, path = "unix.rs")]
pub mod win;
#[cfg(windows)]
#[allow(unsafe_code)]
mod win_net;
