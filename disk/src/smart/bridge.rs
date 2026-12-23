//! ATA and NVMe commands inside SCSI commands: the SAT standard, and the commands of some makers of USB bridges. The vendor commands
//! go only to a bridge with the USB vendor number of that maker. All values here come from the standards and public descriptions.
use std::io;
use std::sync::Arc;

use super::gate::{Ata, Regs, Wire};

/// The data of one SCSI command.
pub enum Data<'a> {
    None,
    In(&'a mut [u8]),
    Out(&'a [u8]),
}

#[derive(Debug, Default)]
pub struct Reply {
    /// The SCSI status: 0 good, 2 check condition.
    pub status: u8,
    /// The number of bytes that came in.
    pub got: usize,
    pub sense: Vec<u8>,
}

/// The call of the system that sends one SCSI command.
pub trait Port: Send + Sync {
    fn send(&self, cdb: &[u8], data: Data, seconds: u32) -> io::Result<Reply>;
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Bridge {
    /// ATA PASS-THROUGH (16) of SAT, also for SATA disks on Linux.
    Sat16,
    Sat12,
    JMicron,
    Cypress,
    Sunplus,
    /// NVMe disks in a USB case.
    NvmeJMicron,
    NvmeRealtek,
    NvmeAsmedia,
}

impl Bridge {
    pub fn name(self) -> &'static str {
        match self {
            Bridge::Sat16 | Bridge::Sat12 => "SAT",
            Bridge::JMicron => "JMicron",
            Bridge::Cypress => "Cypress",
            Bridge::Sunplus => "Sunplus",
            Bridge::NvmeJMicron => "JMicron NVMe",
            Bridge::NvmeRealtek => "Realtek NVMe",
            Bridge::NvmeAsmedia => "ASMedia NVMe",
        }
    }
}

/// SAT ATA PASS-THROUGH (16). `data`: the command returns data. A command without data asks for the registers in the sense data.
pub fn sat16(tf: &Ata, data: bool) -> [u8; 16] {
    let mut c = [0u8; 16];
    c[0] = 0x85;
    c[1] = if data { 4 << 1 } else { 3 << 1 } | u8::from(tf.ext());
    c[2] = if data { 0x0E } else { 0x20 };
    c[4] = tf.features;
    c[5] = (tf.count >> 8) as u8;
    c[6] = tf.count as u8;
    c[8] = tf.lba as u8;
    c[10] = (tf.lba >> 8) as u8;
    c[12] = (tf.lba >> 16) as u8;
    c[13] = tf.device;
    if tf.ext() {
        c[7] = (tf.lba >> 24) as u8;
        c[9] = (tf.lba >> 32) as u8;
        c[11] = (tf.lba >> 40) as u8;
    } else {
        c[13] |= (tf.lba >> 24) as u8 & 0x0F;
    }
    c[14] = tf.command;
    c
}

/// SAT ATA PASS-THROUGH (12): only for 28-bit commands.
pub fn sat12(tf: &Ata, data: bool) -> [u8; 12] {
    let mut c = [0u8; 12];
    c[0] = 0xA1;
    c[1] = if data { 4 << 1 } else { 3 << 1 };
    c[2] = if data { 0x0E } else { 0x20 };
    c[3] = tf.features;
    c[4] = tf.count as u8;
    c[5] = tf.lba as u8;
    c[6] = (tf.lba >> 8) as u8;
    c[7] = (tf.lba >> 16) as u8;
    c[8] = tf.device | ((tf.lba >> 24) as u8 & 0x0F);
    c[9] = tf.command;
    c
}

/// The CDB of a vendor for a 28-bit command that returns `len` bytes.
pub fn vendor_ata(b: Bridge, tf: &Ata, len: usize) -> Option<Vec<u8>> {
    let (lo, mid, hi) = (tf.lba as u8, (tf.lba >> 8) as u8, (tf.lba >> 16) as u8);
    let (f, n, d, cmd) = (tf.features, tf.count as u8, tf.device | 0xA0, tf.command);
    if tf.ext() || len == 0 || len > 0xFFFF {
        return None;
    }
    Some(match b {
        Bridge::JMicron => vec![0xDF, 0x10, 0, (len >> 8) as u8, len as u8, f, n, lo, mid, hi, d, cmd],
        Bridge::Cypress => vec![0x24, 0x24, 0, 0xFE, (len / 512) as u8, 0, f, n, lo, mid, hi, d, cmd, 0, 0, 0],
        Bridge::Sunplus => vec![0xF8, 0, 0x22, 0x10, (len / 512) as u8, f, n, lo, mid, hi, d, cmd],
        _ => return None,
    })
}

/// The registers from the sense data of a SAT command: the descriptor form (72h) or the fixed form (70h).
pub fn sat_registers(sense: &[u8]) -> Option<Regs> {
    match sense.first()? & 0x7F {
        0x72 | 0x73 => {
            let end = sense.len().min(8 + usize::from(*sense.get(7)?));
            let mut at = 8;
            while at + 2 <= end {
                let len = usize::from(sense[at + 1]) + 2;
                if sense[at] == 0x09 && len >= 14 && at + 14 <= sense.len() {
                    let d = &sense[at..at + 14];
                    let ext = d[2] & 1 != 0;
                    let mut lba = u64::from(d[7]) | u64::from(d[9]) << 8 | u64::from(d[11]) << 16;
                    let mut count = u16::from(d[5]);
                    if ext {
                        lba |= u64::from(d[6]) << 24 | u64::from(d[8]) << 32 | u64::from(d[10]) << 40;
                        count |= u16::from(d[4]) << 8;
                    } else {
                        lba |= u64::from(d[12] & 0x0F) << 24;
                    }
                    return Some(Regs { error: d[3], count, lba, device: d[12], status: d[13] });
                }
                at += len;
            }
            None
        }
        // the fixed form has only the low 24 bits of the LBA
        0x70 | 0x71 if sense.len() >= 14 && sense[12] == 0 && sense[13] == 0x1D => Some(Regs {
            error: sense[3],
            status: sense[4],
            device: sense[5],
            count: u16::from(sense[6]),
            lba: u64::from(sense[9]) | u64::from(sense[10]) << 8 | u64::from(sense[11]) << 16,
        }),
        _ => None,
    }
}

/// The sense key, the code and the qualifier.
pub fn sense_code(s: &[u8]) -> (u8, u8, u8) {
    let at = |i: usize| s.get(i).copied().unwrap_or(0);
    match at(0) & 0x7F {
        0x72 | 0x73 => (at(1) & 0x0F, at(2), at(3)),
        _ => (at(2) & 0x0F, at(12), at(13)),
    }
}

/// Sends a SCSI command and makes an error from a bad status. "Recovered error" is not an error.
pub fn good(port: &dyn Port, cdb: &[u8], data: Data, seconds: u32) -> io::Result<usize> {
    let r = port.send(cdb, data, seconds)?;
    if r.status == 0 || (r.status == 2 && matches!(sense_code(&r.sense).0, 0 | 1)) {
        return Ok(r.got);
    }
    let (key, asc, ascq) = sense_code(&r.sense);
    let kind = if key == 5 { io::ErrorKind::Unsupported } else { io::ErrorKind::Other };
    Err(io::Error::new(kind, format!("The disk answered with an error (sense {key:X}/{asc:02X}/{ascq:02X}).")))
}

fn no<T>() -> io::Result<T> {
    Err(io::Error::new(io::ErrorKind::Unsupported, "The USB bridge does not pass this command."))
}

/// A disk behind SCSI: a SCSI disk, or an ATA or NVMe disk behind a bridge.
pub struct Scsi {
    pub port: Arc<dyn Port>,
    pub bridge: Bridge,
}

const WAIT: u32 = 10;

impl Scsi {
    /// An NVMe admin command that returns data: only Identify (06h) and Get Log Page (02h).
    fn nvme(&self, opcode: u8, nsid: u32, cdw10: u32, data: &mut [u8]) -> io::Result<()> {
        let len = data.len();
        let got = match self.bridge {
            Bridge::NvmeJMicron => {
                // first the command, in a block of 512 bytes that starts with "NVME"; then the answer
                let mut block = [0u8; 512];
                block[..4].copy_from_slice(b"NVME");
                block[8] = opcode;
                block[12..16].copy_from_slice(&nsid.to_le_bytes());
                block[48..52].copy_from_slice(&cdw10.to_le_bytes());
                let send = [0xA1, 0x80, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0];
                good(&*self.port, &send, Data::Out(&block), WAIT)?;
                let read = [0xA1, 0x82, 0, (len >> 16) as u8, (len >> 8) as u8, len as u8, 0, 0, 0, 0, 0, 0];
                good(&*self.port, &read, Data::In(data), WAIT)?
            }
            Bridge::NvmeRealtek => {
                let mut c = [0u8; 16];
                c[0] = 0xE4;
                c[1..3].copy_from_slice(&(len as u16).to_le_bytes());
                c[3] = opcode;
                c[4] = cdw10 as u8;
                good(&*self.port, &c, Data::In(data), WAIT)?
            }
            Bridge::NvmeAsmedia => {
                let mut c = [0u8; 16];
                c[0] = 0xE6;
                c[1] = opcode;
                c[3] = cdw10 as u8;
                c[6] = (cdw10 >> 16) as u8;
                c[7] = (cdw10 >> 24) as u8;
                good(&*self.port, &c, Data::In(data), WAIT)?
            }
            _ => return no(),
        };
        if got < len.min(512) {
            return Err(io::Error::other("The bridge sent too little data."));
        }
        Ok(())
    }
}

impl Wire for Scsi {
    fn ata(&self, tf: &Ata, data: &mut [u8]) -> io::Result<Regs> {
        let len = data.len();
        let seconds = if matches!(tf.command, 0x40 | 0x42) { 60 } else { WAIT };
        let has = len > 0;
        let (a, b, c);
        let cdb: &[u8] = match self.bridge {
            Bridge::Sat16 => {
                a = sat16(tf, has);
                &a
            }
            Bridge::Sat12 if !tf.ext() => {
                b = sat12(tf, has);
                &b
            }
            Bridge::JMicron | Bridge::Cypress | Bridge::Sunplus => {
                c = match vendor_ata(self.bridge, tf, len) {
                    Some(c) => c,
                    None => return no(),
                };
                &c
            }
            _ => return no(),
        };
        if has {
            if good(&*self.port, cdb, Data::In(data), seconds)? < len {
                return Err(io::Error::other("The disk sent too little data."));
            }
            return Ok(Regs::default());
        }
        let r = self.port.send(cdb, Data::None, seconds)?;
        match sat_registers(&r.sense) {
            Some(regs) => Ok(regs),
            None => Err(io::Error::new(io::ErrorKind::Unsupported, "The bridge does not return the answer of the disk.")),
        }
    }
    fn scsi(&self, cdb: &[u8], data: &mut [u8]) -> io::Result<usize> {
        let data = if data.is_empty() { Data::None } else { Data::In(data) };
        good(&*self.port, cdb, data, 60)
    }
    fn nvme_identify(&self, cns: u32, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        self.nvme(0x06, nsid, cns, data)
    }
    fn nvme_log(&self, page: u8, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        let numd = (data.len() / 4 - 1) as u32;
        self.nvme(0x02, nsid, u32::from(page) | (numd & 0xFFFF) << 16, data)
    }
    fn nvme_selftest(&self, _nsid: u32, _code: u8) -> io::Result<()> {
        no()
    }
}
