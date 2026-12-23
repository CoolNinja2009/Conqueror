//! Windows: the pass-through calls for ATA, SCSI and NVMe, and the ways to talk to one disk.
use std::io;
use std::sync::Arc;

use windows_sys::Win32::Storage::IscsiDisc::{
    ATA_FLAGS_48BIT_COMMAND, ATA_FLAGS_DATA_IN, ATA_FLAGS_DRDY_REQUIRED, ATA_PASS_THROUGH_EX, IOCTL_ATA_PASS_THROUGH, IOCTL_SCSI_PASS_THROUGH,
    SCSI_IOCTL_DATA_IN, SCSI_IOCTL_DATA_OUT, SCSI_IOCTL_DATA_UNSPECIFIED, SCSI_PASS_THROUGH,
};
use windows_sys::Win32::System::Ioctl::{IOCTL_STORAGE_PROTOCOL_COMMAND, IOCTL_STORAGE_QUERY_PROPERTY};

use super::bridge::{Data, Port, Reply, Scsi};
use super::gate::{Ata, Gate, Regs, Wire};
use super::{styles, Bus, Found, Style};
use crate::job::{DiskRef, Fail};
use crate::sys::{self, Handle};

/// Memory with the alignment that the calls want.
struct Buf(Vec<u64>, usize);
impl Buf {
    fn new(len: usize) -> Buf {
        Buf(vec![0u64; len.div_ceil(8)], len)
    }
    fn bytes(&mut self) -> &mut [u8] {
        // SAFETY: the vector has at least `self.1` bytes, and each byte value is valid.
        unsafe { std::slice::from_raw_parts_mut(self.0.as_mut_ptr().cast(), self.1) }
    }
    fn put(&mut self, at: usize, v: u32) {
        self.bytes()[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }
    /// One call with this memory for the request and for the answer.
    fn call(&mut self, h: &Handle, code: u32) -> io::Result<usize> {
        let len = self.1;
        let p = self.bytes().as_mut_ptr();
        let mut got = 0u32;
        // SAFETY: the memory lives until the end of the call, and the call is synchronous.
        let ok = unsafe {
            windows_sys::Win32::System::IO::DeviceIoControl(h.0, code, p.cast(), len as u32, p.cast(), len as u32, &mut got, std::ptr::null_mut())
        };
        if ok == 0 { Err(io::Error::last_os_error()) } else { Ok(got as usize) }
    }
}

const SENSE: usize = 32;

struct Pass(Arc<Handle>);

impl Port for Pass {
    fn send(&self, cdb: &[u8], data: Data, seconds: u32) -> io::Result<Reply> {
        let head = size_of::<SCSI_PASS_THROUGH>().next_multiple_of(8);
        let at = head + SENSE;
        let (len, direction) = match &data {
            Data::None => (0, SCSI_IOCTL_DATA_UNSPECIFIED),
            Data::In(d) => (d.len(), SCSI_IOCTL_DATA_IN),
            Data::Out(d) => (d.len(), SCSI_IOCTL_DATA_OUT),
        };
        let mut b = Buf::new(at + len.max(1));
        // SAFETY: the structure is plain data, and zero is valid for each member.
        let mut p: SCSI_PASS_THROUGH = unsafe { std::mem::zeroed() };
        p.Length = size_of::<SCSI_PASS_THROUGH>() as u16;
        p.CdbLength = cdb.len().min(16) as u8;
        p.Cdb[..cdb.len().min(16)].copy_from_slice(&cdb[..cdb.len().min(16)]);
        p.SenseInfoLength = SENSE as u8;
        p.SenseInfoOffset = head as u32;
        p.DataIn = direction as u8;
        p.DataTransferLength = len as u32;
        p.DataBufferOffset = if len == 0 { 0 } else { at };
        p.TimeOutValue = seconds;
        // SAFETY: the memory is larger than the structure and aligned to 8.
        unsafe { b.0.as_mut_ptr().cast::<SCSI_PASS_THROUGH>().write(p) };
        if let Data::Out(d) = &data {
            b.bytes()[at..at + len].copy_from_slice(d);
        }
        b.call(&self.0, IOCTL_SCSI_PASS_THROUGH)?;
        // SAFETY: as above.
        let p = unsafe { b.0.as_ptr().cast::<SCSI_PASS_THROUGH>().read() };
        let sense = b.bytes()[head..head + usize::from(p.SenseInfoLength).min(SENSE)].to_vec();
        let got = (p.DataTransferLength as usize).min(len);
        if let Data::In(d) = data {
            d[..got].copy_from_slice(&b.bytes()[at..at + got]);
        }
        Ok(Reply { status: p.ScsiStatus, got, sense })
    }
}

/// A SATA disk: IOCTL_ATA_PASS_THROUGH.
struct NativeAta(Arc<Handle>);

impl Wire for NativeAta {
    fn ata(&self, tf: &Ata, data: &mut [u8]) -> io::Result<Regs> {
        let at = size_of::<ATA_PASS_THROUGH_EX>().next_multiple_of(8);
        let mut b = Buf::new(at + data.len());
        // SAFETY: the structure is plain data, and zero is valid for each member.
        let mut p: ATA_PASS_THROUGH_EX = unsafe { std::mem::zeroed() };
        p.Length = size_of::<ATA_PASS_THROUGH_EX>() as u16;
        let mut flags = ATA_FLAGS_DRDY_REQUIRED;
        if !data.is_empty() {
            flags |= ATA_FLAGS_DATA_IN;
        }
        if tf.ext() {
            flags |= ATA_FLAGS_48BIT_COMMAND;
        }
        p.AtaFlags = flags as u16;
        p.DataTransferLength = data.len() as u32;
        p.DataBufferOffset = if data.is_empty() { 0 } else { at };
        p.TimeOutValue = if matches!(tf.command, 0x40 | 0x42) { 60 } else { 10 };
        let byte = |shift: u32| (tf.lba >> shift) as u8;
        let device = if tf.ext() { tf.device } else { tf.device | 0xA0 | (byte(24) & 0x0F) };
        p.CurrentTaskFile = [tf.features, tf.count as u8, byte(0), byte(8), byte(16), device, tf.command, 0];
        if tf.ext() {
            p.PreviousTaskFile = [0, (tf.count >> 8) as u8, byte(24), byte(32), byte(40), 0, 0, 0];
        }
        // SAFETY: the memory is larger than the structure and aligned to 8.
        unsafe { b.0.as_mut_ptr().cast::<ATA_PASS_THROUGH_EX>().write(p) };
        let got = b.call(&self.0, IOCTL_ATA_PASS_THROUGH)?;
        // SAFETY: as above.
        let p = unsafe { b.0.as_ptr().cast::<ATA_PASS_THROUGH_EX>().read() };
        let (c, old) = (p.CurrentTaskFile, p.PreviousTaskFile);
        let mut lba = u64::from(c[2]) | u64::from(c[3]) << 8 | u64::from(c[4]) << 16;
        let mut count = u16::from(c[1]);
        if tf.ext() {
            lba |= u64::from(old[2]) << 24 | u64::from(old[3]) << 32 | u64::from(old[4]) << 40;
            count |= u16::from(old[1]) << 8;
        } else {
            lba |= u64::from(c[5] & 0x0F) << 24;
        }
        if !data.is_empty() {
            if got < at + data.len() {
                return Err(io::Error::other("The disk sent too little data."));
            }
            data.copy_from_slice(&b.bytes()[at..at + data.len()]);
        }
        Ok(Regs { error: c[0], status: c[6], device: c[5], count, lba })
    }
    fn scsi(&self, _: &[u8], _: &mut [u8]) -> io::Result<usize> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn nvme_identify(&self, _: u32, _: u32, _: &mut [u8]) -> io::Result<()> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn nvme_log(&self, _: u8, _: u32, _: &mut [u8]) -> io::Result<()> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn nvme_selftest(&self, _: u32, _: u8) -> io::Result<()> {
        Err(io::ErrorKind::Unsupported.into())
    }
}

const ADAPTER_PROTOCOL: u32 = 49; // StorageAdapterProtocolSpecificProperty
const DEVICE_PROTOCOL: u32 = 50; // StorageDeviceProtocolSpecificProperty

/// An NVMe disk: identify and logs through IOCTL_STORAGE_QUERY_PROPERTY, which needs no write access.
struct NativeNvme(Arc<Handle>);

impl NativeNvme {
    /// `kind` is the data type: 1 identify, 2 log page.
    fn query(&self, property: u32, kind: u32, value: u32, sub: u32, data: &mut [u8]) -> io::Result<()> {
        // STORAGE_PROPERTY_QUERY (8 bytes), then STORAGE_PROTOCOL_SPECIFIC_DATA (40 bytes), then the data
        let mut b = Buf::new(48 + data.len());
        b.put(0, property);
        b.put(8, 3); // ProtocolTypeNvme
        b.put(12, kind);
        b.put(16, value);
        b.put(20, sub);
        b.put(24, 40); // the data is after the structure
        b.put(28, data.len() as u32);
        let got = b.call(&self.0, IOCTL_STORAGE_QUERY_PROPERTY)?;
        // the answer: two numbers of 4 bytes, then the same structure
        let u = |b: &mut Buf, at: usize| u32::from_le_bytes(b.bytes()[at..at + 4].try_into().unwrap_or_default()) as usize;
        let at = 8 + u(&mut b, 24);
        if got < 48 || u(&mut b, 28) < data.len() || at.checked_add(data.len()).is_none_or(|end| end > got) {
            return Err(io::Error::other("The disk sent too little data."));
        }
        data.copy_from_slice(&b.bytes()[at..at + data.len()]);
        Ok(())
    }
}

impl Wire for NativeNvme {
    fn ata(&self, _: &Ata, _: &mut [u8]) -> io::Result<Regs> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn scsi(&self, _: &[u8], _: &mut [u8]) -> io::Result<usize> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn nvme_identify(&self, cns: u32, nsid: u32, data: &mut [u8]) -> io::Result<()> {
        let property = if cns == 1 { ADAPTER_PROTOCOL } else { DEVICE_PROTOCOL };
        self.query(property, 1, cns, nsid, data)
    }
    fn nvme_log(&self, page: u8, _nsid: u32, data: &mut [u8]) -> io::Result<()> {
        // the sub value is the offset in the log; the driver selects the namespace
        self.query(DEVICE_PROTOCOL, 2, u32::from(page), 0, data)
    }
    fn nvme_selftest(&self, nsid: u32, code: u8) -> io::Result<()> {
        // STORAGE_PROTOCOL_COMMAND: 20 numbers of 4 bytes, then the command of 64 bytes
        let mut b = Buf::new(80 + 64);
        b.put(0, 1); // version
        b.put(4, 84); // length of the structure
        b.put(8, 3); // ProtocolTypeNvme
        b.put(12, 0x8000_0000); // the request is for the controller
        b.put(24, 64); // length of the command
        b.put(40, 10); // seconds
        b.put(56, 1); // an admin command
        b.put(80, 0x14); // Device Self-test
        b.put(84, nsid);
        b.put(120, u32::from(code));
        b.call(&self.0, IOCTL_STORAGE_PROTOCOL_COMMAND).map_err(|e| {
            if e.kind() == io::ErrorKind::PermissionDenied { e } else { io::Error::new(io::ErrorKind::Unsupported, e.to_string()) }
        })?;
        let status = u32::from_le_bytes(b.bytes()[16..20].try_into().unwrap_or_default());
        if status > 1 {
            return Err(io::Error::other("The disk did not start the self-test."));
        }
        Ok(())
    }
}

/// The values of STORAGE_BUS_TYPE.
fn bus(n: u32) -> Bus {
    match n {
        2 | 3 | 11 => Bus::Ata,
        7 => Bus::Usb,
        17 => Bus::Nvme,
        1 | 4..=6 | 8..=10 => Bus::Scsi,
        _ => Bus::None,
    }
}

fn gate(h: &Arc<Handle>, style: Style) -> Gate {
    Gate::new(match style {
        Style::Ata => Box::new(NativeAta(h.clone())),
        Style::Nvme(None) => Box::new(NativeNvme(h.clone())),
        Style::Bridged(b) | Style::Nvme(Some(b)) => Box::new(Scsi { port: Arc::new(Pass(h.clone())), bridge: b }),
        Style::Scsi => Box::new(Scsi { port: Arc::new(Pass(h.clone())), bridge: super::bridge::Bridge::Sat16 }),
    })
}

pub fn open(d: &DiskRef) -> Result<Found, Fail> {
    // Windows wants write access for the pass-through calls. Without rights only the NVMe values can come.
    let (h, limited) = match sys::open_commands(d) {
        Ok(h) => (h, false),
        Err(e) if e.code == "denied" => (sys::open_facts(d)?, true),
        Err(e) => return Err(e),
    };
    let desc = sys::descriptor(&h)?;
    let bus = bus(desc.get(28..32).map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap_or_default())));
    if limited && bus != Bus::Nvme {
        return Err(Fail::new("denied", "Health values need administrator rights."));
    }
    let vendor = if bus == Bus::Usb { crate::facts::usb_vendor(d.number) } else { 0 };
    let ssd = crate::facts::seek_penalty(&h).map(|p| !p);
    let sector = crate::facts::sector_size(&h).unwrap_or(512);
    let h = Arc::new(h);
    let tries = styles(bus, vendor).into_iter().map(|s| (s, gate(&h, s))).collect();
    Ok(Found { tries, ssd, sector })
}
