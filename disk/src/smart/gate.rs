//! The gate to a disk: the only way to send a command. It lets through the commands that read, and the commands that start or stop a
//! self-test. All other commands are refused here, before they reach the system.
use std::io;

/// An ATA command. `count` is also the number of 512 byte blocks of a command that returns data.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Ata {
    pub command: u8,
    pub features: u8,
    pub count: u16,
    pub lba: u64,
    pub device: u8,
}
impl Ata {
    /// True for a 48-bit command.
    pub fn ext(&self) -> bool {
        matches!(self.command, 0x27 | 0x2F | 0x42)
    }
}

/// The registers after an ATA command. They are zero when the path does not return them (a command with data through a bridge).
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Regs {
    pub status: u8,
    pub error: u8,
    pub count: u16,
    pub lba: u64,
    pub device: u8,
}

/// The path to the disk. The methods of `Gate` check each command before they call it.
pub trait Wire: Send {
    /// An empty `data`: a command without data.
    fn ata(&self, tf: &Ata, data: &mut [u8]) -> io::Result<Regs>;
    /// The number of bytes that the disk sent.
    fn scsi(&self, cdb: &[u8], data: &mut [u8]) -> io::Result<usize>;
    fn nvme_identify(&self, cns: u32, nsid: u32, data: &mut [u8]) -> io::Result<()>;
    fn nvme_log(&self, page: u8, nsid: u32, data: &mut [u8]) -> io::Result<()>;
    fn nvme_selftest(&self, nsid: u32, code: u8) -> io::Result<()>;
}

fn refuse() -> io::Error {
    io::Error::new(io::ErrorKind::Unsupported, "Conqueror does not send this command to a disk.")
}

/// The ATA commands that can go to a disk. `data` is the length of the answer.
pub fn ata_allowed(tf: &Ata, data: usize) -> bool {
    let one = data == 512 && tf.count == 1;
    let none = data == 0;
    let signature = tf.lba >> 8 & 0xFFFF == 0xC24F; // each SMART command has it
    match (tf.command, tf.features) {
        (0xEC, 0) => one,                                  // IDENTIFY DEVICE
        (0xB0, 0xD0 | 0xD1) => one && signature,           // SMART: read data, read thresholds
        (0xB0, 0xD5) => one && signature,                  // SMART: read log
        (0xB0, 0xDA) => none && signature,                 // SMART: status
        // SMART: self-test in the background (short, long) and stop. The captive tests stop the disk for the system.
        (0xB0, 0xD4) => none && signature && matches!(tf.lba & 0xFF, 0x01 | 0x02 | 0x7F),
        (0x2F, 0) => data > 0 && data == usize::from(tf.count) * 512 && data <= 65536, // READ LOG EXT
        (0xF8 | 0x27, 0) => none,                          // READ NATIVE MAX
        (0xB1, 0xC2) => one,                               // DEVICE CONFIGURATION IDENTIFY. Other features change the disk.
        (0x40 | 0x42, 0) => none,                          // READ VERIFY
        (0xE5, 0) => none,                                 // CHECK POWER MODE
        _ => false,
    }
}

/// The SCSI commands that can go to a disk.
pub fn scsi_allowed(cdb: &[u8]) -> bool {
    let Some(&op) = cdb.first() else { return false };
    let len = match op {
        0x00 | 0x03 | 0x12 | 0x1D => 6,
        0x25 | 0x2F | 0x37 | 0x4D => 10,
        0xB7 => 12,
        0x8F | 0x9E => 16,
        _ => return false,
    };
    if cdb.len() != len {
        return false;
    }
    match op {
        // LOG SENSE: not with "save parameters" and not with "parameter pointer control"
        0x4D => cdb[1] == 0,
        // SEND DIAGNOSTIC: only the self-test codes "short in background", "long in background" and "stop", with no parameter list
        0x1D => matches!(cdb[1], 0x20 | 0x40 | 0x80) && cdb[3] == 0 && cdb[4] == 0,
        // VERIFY without a data transfer
        0x2F | 0x8F => cdb[1] & 0x06 == 0,
        // SERVICE ACTION IN: only READ CAPACITY (16)
        0x9E => cdb[1] == 0x10,
        _ => true,
    }
}

/// The NVMe log pages that a read can ask for: errors, health, firmware, effects, self-test.
pub fn nvme_log_allowed(page: u8) -> bool {
    matches!(page, 0x01 | 0x02 | 0x03 | 0x05 | 0x06)
}

/// A disk that only takes the permitted commands.
pub struct Gate(Box<dyn Wire>);

impl Gate {
    pub fn new(wire: Box<dyn Wire>) -> Gate {
        Gate(wire)
    }
    /// An error bit in the status is an error.
    pub fn ata(&self, tf: &Ata, data: &mut [u8]) -> io::Result<Regs> {
        if !ata_allowed(tf, data.len()) {
            return Err(refuse());
        }
        let r = self.0.ata(tf, data)?;
        if r.status & 0x01 != 0 {
            return Err(io::Error::other("The disk did not accept the command."));
        }
        Ok(r)
    }
    pub fn scsi(&self, cdb: &[u8], data: &mut [u8]) -> io::Result<usize> {
        if !scsi_allowed(cdb) || data.len() > 65535 {
            return Err(refuse());
        }
        Ok(self.0.scsi(cdb, data)?.min(data.len()))
    }
    /// 0: a namespace. 1: the controller.
    pub fn nvme_identify(&self, cns: u32, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        if cns > 1 || data.len() != 4096 {
            return Err(refuse());
        }
        self.0.nvme_identify(cns, nsid, data)
    }
    pub fn nvme_log(&self, page: u8, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        if !nvme_log_allowed(page) || data.is_empty() || data.len() > 4096 || !data.len().is_multiple_of(4) {
            return Err(refuse());
        }
        self.0.nvme_log(page, nsid, data)
    }
    /// 1: short. 2: long. 15: stop.
    pub fn nvme_selftest(&self, nsid: u32, code: u8) -> io::Result<()> {
        if !matches!(code, 1 | 2 | 0xF) {
            return Err(refuse());
        }
        self.0.nvme_selftest(nsid, code)
    }

    // --- verify: the disk reads a range and sends no data (feature 265)

    /// `sectors`: 1 to 65536 with a 48-bit command.
    pub fn ata_verify(&self, lba: u64, sectors: u32) -> io::Result<Regs> {
        if sectors == 0 || sectors > 65536 || lba >= 1 << 48 {
            return Err(refuse());
        }
        let count = (sectors & 0xFFFF) as u16; // 0 is 65536
        self.ata(&Ata { command: 0x42, count, lba, device: 0x40, ..Ata::default() }, &mut [])
    }
    pub fn scsi_verify(&self, lba: u64, sectors: u32) -> io::Result<()> {
        let mut c = [0u8; 16];
        c[0] = 0x8F;
        c[2..10].copy_from_slice(&lba.to_be_bytes());
        c[10..14].copy_from_slice(&sectors.to_be_bytes());
        self.scsi(&c, &mut []).map(|_| ())
    }
    /// NVMe Verify is a command for data (I/O). The system gives no way to send it that only reads, so Conqueror does not send it.
    pub fn nvme_verify(&self, _lba: u64, _sectors: u32) -> io::Result<()> {
        Err(io::Error::new(io::ErrorKind::Unsupported, "This system does not let a program ask an NVMe disk to verify."))
    }
}
