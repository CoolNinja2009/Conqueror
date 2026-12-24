//! `iscsi::Net` on Linux: the start of iscsiadm, the records of open-iscsi and the disks of a session. It runs as root.
//! NOT TESTED AGAINST A SERVER: the rules in iscsi.rs have tests with a made-up system.
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use super::dev::Sys;
use super::iscsi::Net;
use super::linux::{number, Linux};
use super::linux_host::{LinuxHost, PATH};
use super::session::{Area, Host};
use crate::job::Fail;

pub struct LinuxNet;

impl Net for LinuxNet {
    fn admin(&self, args: &[&str]) -> Result<(i32, String), Fail> {
        let path = PATH.split(':').rev().map(|d| Path::new(d).join("iscsiadm")).find(|p| p.is_file()).ok_or_else(|| Fail::unsupported("The program iscsiadm isn't installed."))?;
        let mut run = Command::new(path).args(args).env_clear().env("PATH", PATH).env("LC_ALL", "C").current_dir("/").stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn()?;
        let mut text = Vec::new();
        if let Some(out) = run.stdout.take() {
            // the rest of a very long answer is not necessary, but the pipe must be empty for the end of the program
            let mut out = out;
            out.by_ref().take(1 << 20).read_to_end(&mut text)?;
            std::io::copy(&mut out, &mut std::io::sink())?;
        }
        Ok((run.wait()?.code().unwrap_or(-1), String::from_utf8_lossy(&text).into_owned()))
    }
    fn records(&self) -> Vec<PathBuf> {
        ["/etc/iscsi/nodes", "/var/lib/iscsi/nodes"].map(PathBuf::from).to_vec()
    }
    fn disks(&self, session: u32) -> Result<Vec<(String, u64)>, Fail> {
        let mine = format!("/session{session}/");
        let mut list = Vec::new();
        for e in fs::read_dir("/sys/block")? {
            let e = e?;
            let dir = match fs::canonicalize(e.path()) {
                Ok(d) => d,
                // this disk went away now
                Err(x) if x.kind() == std::io::ErrorKind::NotFound => continue,
                Err(x) => return Err(x.into()),
            };
            if dir.to_string_lossy().contains(&mine) {
                list.push((format!("/dev/{}", e.file_name().to_string_lossy()), number(&dir, "size").saturating_mul(512)));
            }
        }
        list.sort();
        Ok(list)
    }
    fn system(&self, disk: &str) -> Result<bool, Fail> {
        Ok(Linux.facts(disk)?.system)
    }
    fn release(&self, disk: &str) -> Result<(), Fail> {
        match LinuxHost.stuck(disk, &Area::Disk)?.first() {
            Some(d) => Err(Fail::new("locked", format!("{d} is in use."))),
            None => LinuxHost.release(disk, &Area::Disk),
        }
    }
}
