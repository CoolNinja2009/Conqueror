//! Linux: SG_IO for ATA and SCSI, NVME_IOCTL_ADMIN_CMD for NVMe, and the ways to talk to one disk.
use std::fs::File;
use std::io;
use std::os::fd::AsRawFd;
use std::sync::Arc;

use super::bridge::{Bridge, Data, Port, Reply, Scsi};
use super::gate::{Ata, Gate, Regs, Wire};
use super::{styles, Bus, Found, Style};
use crate::job::{DiskRef, Fail};
use crate::sys;

const SG_IO: u64 = 0x2285;
const NVME_IOCTL_ADMIN_CMD: u64 = 0xC048_4E41;
#[cfg(feature = "write")]
const NVME_IOCTL_ID: u64 = 0x4E40;

#[repr(C)]
struct SgIoHdr {
    interface_id: i32,
    dxfer_direction: i32,
    cmd_len: u8,
    mx_sb_len: u8,
    iovec_count: u16,
    dxfer_len: u32,
    dxferp: *mut u8,
    cmdp: *const u8,
    sbp: *mut u8,
    timeout: u32,
    flags: u32,
    pack_id: i32,
    usr_ptr: *mut u8,
    status: u8,
    masked_status: u8,
    msg_status: u8,
    sb_len_wr: u8,
    host_status: u16,
    driver_status: u16,
    resid: i32,
    duration: u32,
    info: u32,
}

pub(crate) struct Sg(pub(crate) Arc<File>);

impl Port for Sg {
    fn send(&self, cdb: &[u8], data: Data, seconds: u32) -> io::Result<Reply> {
        let mut sense = [0u8; 32];
        let (direction, ptr, len) = match data {
            Data::None => (-1, std::ptr::null_mut(), 0),
            Data::In(d) => (-3, d.as_mut_ptr(), d.len()),
            // the kernel only reads from the memory of a transfer to the device
            Data::Out(d) => (-2, d.as_ptr().cast_mut(), d.len()),
        };
        let mut h = SgIoHdr {
            interface_id: i32::from(b'S'),
            dxfer_direction: direction,
            cmd_len: cdb.len() as u8,
            mx_sb_len: sense.len() as u8,
            iovec_count: 0,
            dxfer_len: len as u32,
            dxferp: ptr,
            cmdp: cdb.as_ptr(),
            sbp: sense.as_mut_ptr(),
            timeout: seconds.saturating_mul(1000),
            flags: 0,
            pack_id: 0,
            usr_ptr: std::ptr::null_mut(),
            status: 0,
            masked_status: 0,
            msg_status: 0,
            sb_len_wr: 0,
            host_status: 0,
            driver_status: 0,
            resid: 0,
            duration: 0,
            info: 0,
        };
        // SAFETY: all the memory lives until the end of the call.
        if unsafe { libc::ioctl(self.0.as_raw_fd(), SG_IO as _, &mut h) } != 0 {
            return Err(io::Error::last_os_error());
        }
        if h.host_status != 0 {
            return Err(io::Error::other("The disk did not answer."));
        }
        let got = len.saturating_sub(h.resid.max(0) as usize);
        Ok(Reply { status: h.status, got, sense: sense[..usize::from(h.sb_len_wr).min(sense.len())].to_vec() })
    }
}

/// SCSI commands to an open disk, without the gate. Only the care of a disk (write/care.rs) uses it.
#[cfg(feature = "write")]
pub fn port(f: Arc<File>) -> Box<dyn Port> {
    Box::new(Sg(f))
}

#[repr(C)]
#[derive(Default)]
struct NvmeCmd {
    opcode: u8,
    flags: u8,
    rsvd1: u16,
    nsid: u32,
    cdw2: u32,
    cdw3: u32,
    metadata: u64,
    addr: u64,
    metadata_len: u32,
    data_len: u32,
    cdw10: u32,
    cdw11: u32,
    cdw12: u32,
    cdw13: u32,
    cdw14: u32,
    cdw15: u32,
    timeout_ms: u32,
    result: u32,
}

pub(crate) struct Nvme(pub(crate) Arc<File>);

impl Nvme {
    fn admin(&self, opcode: u8, nsid: u32, cdw10: u32, data: &mut [u8]) -> io::Result<()> {
        self.send(opcode, nsid, (cdw10, 0), data, 10)
    }
    /// The number of the namespace that the file names.
    #[cfg(feature = "write")]
    pub(crate) fn namespace(&self) -> io::Result<u32> {
        // SAFETY: the call has no argument.
        match unsafe { libc::ioctl(self.0.as_raw_fd(), NVME_IOCTL_ID as _) } {
            n if n > 0 => Ok(n as u32),
            _ => Err(io::Error::last_os_error()),
        }
    }
    pub(crate) fn send(&self, opcode: u8, nsid: u32, (cdw10, cdw11): (u32, u32), data: &mut [u8], seconds: u32) -> io::Result<()> {
        let mut c = NvmeCmd {
            opcode,
            nsid,
            cdw10,
            cdw11,
            addr: if data.is_empty() { 0 } else { data.as_mut_ptr() as u64 },
            data_len: data.len() as u32,
            timeout_ms: seconds.saturating_mul(1000),
            ..NvmeCmd::default()
        };
        // SAFETY: the data lives until the end of the call.
        match unsafe { libc::ioctl(self.0.as_raw_fd(), NVME_IOCTL_ADMIN_CMD as _, &mut c) } {
            0 => Ok(()),
            r if r < 0 => Err(io::Error::last_os_error()),
            r => Err(io::Error::other(format!("The disk answered with NVMe status 0x{r:X}."))),
        }
    }
}

impl Wire for Nvme {
    fn ata(&self, _: &Ata, _: &mut [u8]) -> io::Result<Regs> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn scsi(&self, _: &[u8], _: &mut [u8]) -> io::Result<usize> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn nvme_identify(&self, cns: u32, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        self.admin(0x06, nsid, cns, data)
    }
    fn nvme_log(&self, page: u8, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        let numd = (data.len() / 4 - 1) as u32;
        self.admin(0x02, nsid, u32::from(page) | (numd & 0xFFFF) << 16, data)
    }
    fn nvme_selftest(&self, nsid: u32, code: u8) -> io::Result<()> {
        self.admin(0x14, nsid, u32::from(code), &mut [])
    }
}

pub fn open(d: &DiskRef) -> Result<Found, Fail> {
    let f = Arc::new(sys::open_commands(d)?);
    let dir = sys::sys_dir(&f)?;
    let name = dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let usb = crate::facts::usb_folder(&dir);
    let bus = if name.starts_with("nvme") {
        Bus::Nvme
    } else if usb.is_some() {
        Bus::Usb
    } else if name.starts_with("sd") {
        Bus::Scsi
    } else {
        Bus::None
    };
    let vendor = usb.and_then(|u| sys::sys_text(&u, "idVendor")).and_then(|v| u16::from_str_radix(&v, 16).ok()).unwrap_or(0);
    let ssd = sys::sys_text(&dir, "queue/rotational").map(|r| r == "0");
    let sector = sys::sys_text(&dir, "queue/logical_block_size").and_then(|s| s.parse().ok()).unwrap_or(512);
    let tries = styles(bus, vendor)
        .into_iter()
        // Linux sends ATA commands through SCSI for all disks
        .filter(|s| *s != Style::Ata)
        .map(|s| {
            let wire: Box<dyn Wire> = match s {
                Style::Nvme(None) => Box::new(Nvme(f.clone())),
                Style::Bridged(b) | Style::Nvme(Some(b)) => Box::new(Scsi { port: Arc::new(Sg(f.clone())), bridge: b }),
                _ => Box::new(Scsi { port: Arc::new(Sg(f.clone())), bridge: Bridge::Sat16 }),
            };
            (s, Gate::new(wire))
        })
        .collect();
    Ok(Found { tries, ssd, sector })
}
