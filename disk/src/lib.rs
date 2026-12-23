//! The library of ConquerorDisk. Each operation of docs/notes/disks-read-protocol.md is one function `run(&Job) -> Result<Value, Fail>`.
pub mod boot;
pub mod check;
pub mod dev;
pub mod events;
pub mod facts;
pub mod fs;
pub mod ident;
pub mod image;
pub mod job;
pub mod map;
pub mod scan;
pub mod sectors;
pub mod serve;
pub mod smart;
pub mod speed;
pub mod sys;
pub mod table;
