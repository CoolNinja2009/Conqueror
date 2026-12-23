//! `facts`: firmware, speed of the platters, link speed, TRIM and hidden areas. It needs no rights; with rights it tells more.
//! A value that is not known is null. The read does not fail because one value is missing.
use serde_json::{json, Value};

use crate::job::{Fail, Job};
use crate::smart;

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Facts {
    pub firmware: Option<String>,
    /// 0: no moving parts.
    pub rpm: Option<u32>,
    pub now: Option<String>,
    pub max: Option<String>,
    /// One sentence when the disk can be faster.
    pub slow: Option<String>,
    pub trim: Option<bool>,
    /// The size with the hidden area, in bytes.
    pub native_size: Option<u64>,
    pub dco_size: Option<u64>,
    pub hpa: Option<bool>,
    pub bridge: Option<String>,
}

impl Facts {
    pub fn json(&self) -> Value {
        json!({"firmware": self.firmware, "rpm": self.rpm, "link": {"now": self.now, "max": self.max, "slow": self.slow},
               "trim": self.trim, "native_size": self.native_size, "dco_size": self.dco_size, "hpa": self.hpa, "bridge": self.bridge})
    }
}

/// The speed of a PCIe link. `generation`: 1 to 7.
pub fn pcie_text(generation: u32, width: u32) -> Option<String> {
    ((1..=7).contains(&generation) && (1..=32).contains(&width)).then(|| format!("PCIe {generation}.0 x{width}"))
}

/// Puts the PCIe link into the facts. `now` and `max` are (generation, lanes).
pub fn pcie(f: &mut Facts, now: Option<(u32, u32)>, max: Option<(u32, u32)>) {
    f.now = now.and_then(|(g, w)| pcie_text(g, w));
    f.max = max.and_then(|(g, w)| pcie_text(g, w));
    if let (Some(n), Some(m), true) = (now, max, f.now.is_some() && f.max.is_some()) {
        if n.1 < m.1 {
            f.slow = Some("The disk uses fewer lanes than it can. Another slot can be faster.".into());
        } else if n.0 < m.0 {
            f.slow = Some("The disk runs below its full speed. Another slot can be faster, or the PC saves power.".into());
        }
    }
}

/// The USB speeds of a device behind a hub. `speed`: 0 low, 1 full, 2 high. `fast`: it runs at 5 Gb/s or more. `plus`: at 10 Gb/s or more.
pub fn usb(f: &mut Facts, speed: u8, fast: bool, can_fast: bool, plus: bool, can_plus: bool) {
    let now = if plus {
        "USB 10 Gb/s or faster"
    } else if fast {
        "USB 5 Gb/s"
    } else {
        match speed {
            0 => "USB 1.5 Mb/s",
            1 => "USB 12 Mb/s",
            2 => "USB 480 Mb/s",
            _ => return,
        }
    };
    f.now = Some(now.into());
    f.max = Some(if can_plus || plus { "USB 10 Gb/s or faster" } else if can_fast || fast { "USB 5 Gb/s" } else { now }.into());
    if can_fast && !fast {
        f.slow = Some("The disk runs at USB 2 speed, but it can be much faster. Try another port or cable.".into());
    } else if can_plus && !plus {
        f.slow = Some("The disk can be faster on another port or with another cable.".into());
    }
}

/// What the disk itself tells, with administrator rights.
pub fn from_disk(f: &mut Facts, disk: &smart::Disk) {
    use smart::bridge::Bridge;
    if let smart::Style::Bridged(b) | smart::Style::Nvme(Some(b)) = disk.style {
        if !matches!(b, Bridge::Sat16 | Bridge::Sat12) {
            f.bridge = Some(b.name().into());
        }
    }
    let firmware = disk.identity.as_ref().map(|i| &i.firmware).or(disk.controller.as_ref().map(|c| &c.firmware));
    if let Some(v) = firmware.filter(|s| !s.is_empty()) {
        f.firmware = Some(v.clone());
    }
    let Some(id) = &disk.identity else { return };
    f.rpm = id.rpm.or(f.rpm);
    f.trim = Some(id.trim);
    // behind USB the SATA link is inside the case, so the USB link stays
    let usb = f.now.as_deref().is_some_and(|n| n.starts_with("USB"));
    if !usb && (id.link_now.is_some() || id.link_max.is_some()) {
        f.now = id.link_now.map(Into::into);
        f.max = id.link_max.map(Into::into);
        f.slow = match (id.link_now, id.link_max) {
            (Some(n), Some(m)) if n != m => Some("The disk runs below its full SATA speed. Another port or cable can help.".into()),
            _ => None,
        };
    }
    let areas = disk.areas();
    let bytes = |n: u64| n.checked_mul(disk.sector);
    f.native_size = areas.native_sectors.and_then(bytes);
    f.dco_size = areas.dco_sectors.and_then(bytes);
    f.hpa = if id.hpa { areas.native_sectors.map(|n| n > id.sectors) } else { Some(false) };
}

#[cfg(windows)]
pub use win::{sector_size, seek_penalty, usb_vendor};

#[cfg(windows)]
mod win {
    use std::ptr::{null, null_mut};

    use windows_sys::Win32::Devices::DeviceAndDriverInstallation::*;
    use windows_sys::Win32::Devices::Properties::DEVPKEY_Device_Address;
    use windows_sys::Win32::Devices::Usb::{
        GUID_DEVINTERFACE_USB_HUB, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2,
    };
    use windows_sys::Win32::Foundation::{DEVPROPKEY, GENERIC_WRITE, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::System::Ioctl::{
        GUID_DEVINTERFACE_DISK, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, IOCTL_STORAGE_GET_DEVICE_NUMBER, IOCTL_STORAGE_QUERY_PROPERTY,
    };

    use super::Facts;
    use crate::sys::{self, Handle};

    fn property(h: &Handle, id: u32) -> Option<Vec<u8>> {
        let mut q = [0u8; 12];
        q[..4].copy_from_slice(&id.to_le_bytes());
        let mut out = vec![0u8; 64];
        let n = sys::ioctl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, &mut out).ok()?;
        out.truncate(n);
        Some(out)
    }
    /// True for a disk with moving parts.
    pub fn seek_penalty(h: &Handle) -> Option<bool> {
        property(h, 7)?.get(8).map(|v| *v != 0)
    }
    fn trim(h: &Handle) -> Option<bool> {
        property(h, 8)?.get(8).map(|v| *v != 0)
    }
    pub fn sector_size(h: &Handle) -> Option<u64> {
        let mut g = [0u8; 256];
        sys::ioctl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, &[], &mut g).ok()?;
        Some(u64::from(u32::from_le_bytes([g[20], g[21], g[22], g[23]]))).filter(|s| *s >= 512)
    }

    /// The device node of the disk with this number.
    fn devnode(number: i64) -> Option<u32> {
        // SAFETY: the list is destroyed below, and each buffer lives until the end of its call.
        unsafe {
            let set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, null(), null_mut(), DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
            if set == INVALID_HANDLE_VALUE as HDEVINFO {
                return None;
            }
            let mut found = None;
            for index in 0..512 {
                let mut face: SP_DEVICE_INTERFACE_DATA = std::mem::zeroed();
                face.cbSize = size_of::<SP_DEVICE_INTERFACE_DATA>() as u32;
                if SetupDiEnumDeviceInterfaces(set, null(), &GUID_DEVINTERFACE_DISK, index, &mut face) == 0 {
                    break;
                }
                let mut buf = [0u64; 256];
                let detail = buf.as_mut_ptr().cast::<SP_DEVICE_INTERFACE_DETAIL_DATA_W>();
                (*detail).cbSize = size_of::<SP_DEVICE_INTERFACE_DETAIL_DATA_W>() as u32;
                let mut info: SP_DEVINFO_DATA = std::mem::zeroed();
                info.cbSize = size_of::<SP_DEVINFO_DATA>() as u32;
                if SetupDiGetDeviceInterfaceDetailW(set, &face, detail, size_of_val(&buf) as u32, null_mut(), &mut info) == 0 {
                    continue;
                }
                let at = std::mem::offset_of!(SP_DEVICE_INTERFACE_DETAIL_DATA_W, DevicePath);
                let chars = std::slice::from_raw_parts(buf.as_ptr().cast::<u8>().add(at).cast::<u16>(), (size_of_val(&buf) - at) / 2);
                let path = String::from_utf16_lossy(chars.split(|c| *c == 0).next().unwrap_or(&[]));
                let Ok(h) = sys::open(&path, 0, 0) else { continue };
                let mut n = [0u8; 12];
                if sys::ioctl(&h, IOCTL_STORAGE_GET_DEVICE_NUMBER, &[], &mut n).is_ok()
                    && i64::from(u32::from_le_bytes([n[4], n[5], n[6], n[7]])) == number
                {
                    found = Some(info.DevInst);
                    break;
                }
            }
            SetupDiDestroyDeviceInfoList(set);
            found
        }
    }

    fn parent(node: u32) -> Option<u32> {
        let mut p = 0;
        // SAFETY: the call writes one number.
        (unsafe { CM_Get_Parent(&mut p, node, 0) } == CR_SUCCESS).then_some(p)
    }
    fn instance(node: u32) -> String {
        let mut b = [0u16; 512];
        // SAFETY: the length of the buffer goes with it.
        if unsafe { CM_Get_Device_IDW(node, b.as_mut_ptr(), b.len() as u32, 0) } != CR_SUCCESS {
            return String::new();
        }
        String::from_utf16_lossy(b.split(|c| *c == 0).next().unwrap_or(&[])).to_ascii_uppercase()
    }
    fn number(node: u32, key: &DEVPROPKEY) -> Option<u32> {
        let (mut kind, mut value, mut size) = (0u32, 0u32, 4u32);
        // SAFETY: the value has 4 bytes and `size` tells that.
        let r = unsafe { CM_Get_DevNode_PropertyW(node, key, &mut kind, (&raw mut value).cast(), &mut size, 0) };
        (r == CR_SUCCESS && size == 4).then_some(value)
    }
    /// The first node from the disk up, the disk first, that `is` accepts.
    fn above(mut node: u32, is: impl Fn(&str) -> bool) -> Option<(u32, String)> {
        for _ in 0..12 {
            let id = instance(node);
            if is(&id) {
                return Some((node, id));
            }
            node = parent(node)?;
        }
        None
    }
    /// The USB device of a disk: "USB\VID_xxxx&PID_yyyy\...", not one interface of it (MI_).
    fn usb_device(disk: u32) -> Option<(u32, String)> {
        above(disk, |id| id.starts_with("USB\\VID_") && !id.contains("&MI_"))
    }
    fn hex4<'a>(id: &'a str, tag: &str) -> Option<&'a str> {
        id.find(tag).and_then(|at| id.get(at + tag.len()..at + tag.len() + 4))
    }
    fn vendor_of(id: &str) -> u16 {
        hex4(id, "VID_").and_then(|v| u16::from_str_radix(v, 16).ok()).unwrap_or(0)
    }

    /// The USB vendor number of the bridge of this disk. 0: not known.
    pub fn usb_vendor(disk: i64) -> u16 {
        devnode(disk).and_then(usb_device).map_or(0, |(_, id)| vendor_of(&id))
    }

    /// The property set of the PCI device: DEVPKEY_PciDevice_CurrentLinkSpeed and its neighbours.
    fn pci_key(pid: u32) -> DEVPROPKEY {
        DEVPROPKEY { fmtid: windows_sys::core::GUID::from_u128(0x3ab22e31_8264_4b4e_9af5_a8d2d8e33e62), pid }
    }

    fn pcie(f: &mut Facts, disk: u32) {
        let Some((node, _)) = above(disk, |id| id.starts_with("PCI\\")) else { return };
        let pair = |speed, width| Some((number(node, &pci_key(speed))?, number(node, &pci_key(width))?));
        super::pcie(f, pair(9, 10), pair(11, 12));
    }

    fn usb(f: &mut Facts, disk: u32) {
        let Some((device, id)) = usb_device(disk) else { return };
        f.bridge = Some(format!("USB {:04X}:{}", vendor_of(&id), hex4(&id, "PID_").unwrap_or("?")));
        let (Some(port), Some(hub)) = (number(device, &DEVPKEY_Device_Address), parent(device)) else { return };
        let hub_id: Vec<u16> = instance(hub).encode_utf16().chain([0]).collect();
        let mut list = [0u16; 1024];
        // SAFETY: the ID ends with 0, and the length of the list goes with it.
        let r = unsafe {
            CM_Get_Device_Interface_ListW(
                &GUID_DEVINTERFACE_USB_HUB,
                hub_id.as_ptr(),
                list.as_mut_ptr(),
                list.len() as u32,
                CM_GET_DEVICE_INTERFACE_LIST_PRESENT,
            )
        };
        let path = String::from_utf16_lossy(list.split(|c| *c == 0).next().unwrap_or(&[]));
        if r != CR_SUCCESS || path.is_empty() {
            return;
        }
        // a hub is not a disk: the calls below only read, but the system wants this access for them
        let Ok(h) = sys::open(&path, GENERIC_WRITE, 0) else { return };
        let mut ex = [0u8; 256];
        ex[..4].copy_from_slice(&port.to_le_bytes());
        let mut out = ex;
        if sys::ioctl(&h, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, &ex, &mut out).is_err() {
            return;
        }
        let speed = out[23];
        let mut v2 = [0u8; 16];
        v2[..4].copy_from_slice(&port.to_le_bytes());
        v2[4..8].copy_from_slice(&16u32.to_le_bytes());
        v2[8..12].copy_from_slice(&4u32.to_le_bytes()); // the caller knows USB 3
        let mut o = v2;
        let flags = match sys::ioctl(&h, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2, &v2, &mut o) {
            Ok(_) => u32::from_le_bytes([o[12], o[13], o[14], o[15]]),
            Err(_) => 0,
        };
        super::usb(f, speed, flags & 1 != 0 || speed >= 3, flags & 2 != 0, flags & 4 != 0, flags & 8 != 0);
    }

    pub(super) fn read(d: &crate::job::DiskRef) -> Result<Facts, crate::job::Fail> {
        let h = sys::open_facts(d)?;
        let desc = sys::descriptor(&h)?;
        let bus = desc.get(28..32).map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
        let mut f = Facts {
            firmware: Some(sys::descriptor_text(&desc, 20)).filter(|s| !s.is_empty()),
            rpm: (seek_penalty(&h) == Some(false)).then_some(0),
            trim: trim(&h),
            ..Facts::default()
        };
        if let Some(node) = devnode(d.number) {
            match bus {
                7 => usb(&mut f, node),
                17 => pcie(&mut f, node),
                _ => {}
            }
        }
        Ok(f)
    }
}

#[cfg(target_os = "linux")]
pub use linux::usb_folder;

#[cfg(target_os = "linux")]
mod linux {
    use std::fs;
    use std::path::{Path, PathBuf};

    use super::Facts;
    use crate::sys::sys_text;

    fn up(dir: &Path, name: &str) -> Option<PathBuf> {
        dir.ancestors().take_while(|d| d.as_os_str() != "/sys").find(|d| d.join(name).is_file()).map(Path::to_path_buf)
    }
    /// The folder in /sys of the USB device above a disk.
    pub fn usb_folder(dir: &Path) -> Option<PathBuf> {
        up(dir, "idVendor")
    }

    /// "8.0 GT/s PCIe" to the generation.
    fn generation(text: &str) -> Option<u32> {
        let speed: f64 = text.split_whitespace().next()?.parse().ok()?;
        [2.5, 5.0, 8.0, 16.0, 32.0, 64.0].iter().position(|s| *s == speed).map(|i| i as u32 + 1)
    }

    pub(super) fn read(d: &crate::job::DiskRef) -> Result<Facts, crate::job::Fail> {
        let name = d.path.strip_prefix("/dev/").filter(|n| !n.is_empty() && !n.contains('/') && !n.starts_with('.'));
        let Some(name) = name else { return Err(crate::job::Fail::protocol("The path of the disk is not valid.")) };
        // /sys needs no rights, so the disk itself does not open here
        let dir = fs::canonicalize(format!("/sys/class/block/{name}"))?;
        let sectors = sys_text(&dir, "size").and_then(|s| s.parse::<u64>().ok());
        if sectors.and_then(|s| s.checked_mul(512)) != Some(d.size) {
            return Err(crate::job::Fail::new("identity", "This is not the disk of the request: the size is different."));
        }
        let text = |n: &str| sys_text(&dir, n);
        let mut f = Facts {
            firmware: text("device/firmware_rev").or_else(|| text("device/rev")),
            rpm: (text("queue/rotational").as_deref() == Some("0")).then_some(0),
            trim: text("queue/discard_max_bytes").map(|v| v != "0"),
            ..Facts::default()
        };
        if let Some(u) = usb_folder(&dir) {
            f.bridge = sys_text(&u, "idVendor")
                .zip(sys_text(&u, "idProduct"))
                .map(|(v, p)| format!("USB {}:{}", v.to_uppercase(), p.to_uppercase()));
            let number = |n: &str| sys_text(&u, n).and_then(|s| s.parse::<f64>().ok()).unwrap_or(0.0);
            let (speed, version) = (number("speed"), number("version"));
            let code = if speed >= 480.0 { 2 } else if speed >= 12.0 { 1 } else { 0 };
            if speed > 0.0 {
                // a USB 3 device tells version 2.1 when it runs at USB 2 speed
                super::usb(&mut f, code, speed >= 5000.0, speed >= 5000.0 || version >= 2.1, speed >= 10000.0, version >= 3.1);
            }
        } else if name.starts_with("nvme") {
            if let Some(p) = up(&dir, "current_link_speed") {
                let pair = |s: &str, w: &str| Some((generation(&sys_text(&p, s)?)?, sys_text(&p, w)?.parse().ok()?));
                super::pcie(&mut f, pair("current_link_speed", "current_link_width"), pair("max_link_speed", "max_link_width"));
            }
        } else if let Some(n) = dir.to_string_lossy().split('/').find_map(|p| p.strip_prefix("ata").and_then(|n| n.parse::<u32>().ok())) {
            let speed = sys_text(Path::new(&format!("/sys/class/ata_link/link{n}")), "sata_spd");
            f.now = speed.and_then(|s| s.strip_suffix(" Gbps").map(|v| format!("SATA {} Gb/s", v.trim_end_matches(".0"))));
        }
        Ok(f)
    }
}

#[cfg(target_os = "linux")]
use linux::read;
#[cfg(windows)]
use win::read;

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&[])?;
    let d = job.disk()?;
    if d.image.is_some() {
        return Ok(Facts::default().json());
    }
    let mut f = read(d)?;
    job.alive()?;
    // without rights this fails for most disks, and the facts stay as they are
    if let Ok(disk) = smart::open(d) {
        from_disk(&mut f, &disk);
    }
    Ok(f.json())
}
