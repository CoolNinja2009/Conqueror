//! ConquerorRemote: remote locations for Conqueror, in a process of their own (PRODUCT_SPEC.md, "Implementation
//! and dependencies"). This process alone opens sockets, parses data from other machines and holds credentials.
//! `unsafe` is denied everywhere except the Windows-API module `win`.
#![deny(unsafe_code)]

pub mod backend;
pub mod dl;
pub mod net;
pub mod open;
pub mod proto;
pub mod server;
#[allow(unsafe_code)]
pub mod win;
