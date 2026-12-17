//! MTP devices (phones, cameras, players) through Windows Portable Devices (WPD). Each function blocks: call it on
//! a blocking thread. The objects are made with PortableDeviceFTM, the free-threaded form, so one device can be
//! used from any thread of the multithreaded apartment.

use std::io;

use windows::core::{GUID, HSTRING, PWSTR};
use windows::Win32::Devices::PortableDevices::*;
use windows::Win32::Foundation::PROPERTYKEY;
use windows::Win32::System::Com::StructuredStorage::{PropVariantClear, PROPVARIANT};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoTaskMemFree, IStream, CLSCTX_INPROC_SERVER, COINIT_MULTITHREADED, STGC_DEFAULT,
    STGM_READ,
};
use windows::Win32::System::Variant::{VT_DATE, VT_LPWSTR};

/// Joins this thread to the multithreaded apartment (one time for each thread).
fn com() {
    thread_local!(static DONE: std::cell::Cell<bool> = const { std::cell::Cell::new(false) });
    DONE.with(|d| {
        if !d.get() {
            // S_FALSE (already joined) is fine; RPC_E_CHANGED_MODE can not happen on a blocking pool thread.
            let _ = unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) };
            d.set(true);
        }
    });
}

fn err(e: windows::core::Error) -> io::Error {
    // HRESULT_FROM_WIN32 codes become their Win32 errors, so that io::ErrorKind works (NotFound and others).
    let h = e.code().0 as u32;
    if h & 0xFFFF_0000 == 0x8007_0000 {
        io::Error::from_raw_os_error((h & 0xFFFF) as i32)
    } else {
        io::Error::other(e.message())
    }
}

fn take(p: PWSTR) -> String {
    if p.is_null() {
        return String::new();
    }
    let s = unsafe { p.to_string() }.unwrap_or_default();
    unsafe { CoTaskMemFree(Some(p.0 as *const _)) };
    s
}

/// The MTP devices that Windows knows now: (PnP id, friendly name).
pub fn devices() -> io::Result<Vec<(String, String)>> {
    com();
    unsafe {
        let m: IPortableDeviceManager = CoCreateInstance(&PortableDeviceManager, None, CLSCTX_INPROC_SERVER).map_err(err)?;
        let _ = m.RefreshDeviceList();
        let mut n = 0u32;
        m.GetDevices(std::ptr::null_mut(), &mut n).map_err(err)?;
        let mut ids = vec![PWSTR::null(); n as usize];
        if n > 0 {
            m.GetDevices(ids.as_mut_ptr(), &mut n).map_err(err)?;
        }
        let mut out = Vec::new();
        for p in ids.into_iter().take(n as usize) {
            let id = take(p);
            let h = HSTRING::from(id.as_str());
            let mut len = 0u32;
            let _ = m.GetDeviceFriendlyName(&h, PWSTR::null(), &mut len);
            let mut buf = vec![0u16; len.max(1) as usize];
            let name = if m.GetDeviceFriendlyName(&h, PWSTR(buf.as_mut_ptr()), &mut len).is_ok() {
                String::from_utf16_lossy(&buf[..buf.iter().position(|&c| c == 0).unwrap_or(buf.len())])
            } else {
                String::new()
            };
            out.push((id, name));
        }
        Ok(out)
    }
}

/// An object on a device: a storage, a folder or a file.
#[derive(Debug, Clone)]
pub struct Obj {
    pub id: String,
    pub name: String,
    pub dir: bool,
    pub size: u64,
    /// Milliseconds since 1970 (the device's local time, as WPD gives it); 0 when not known.
    pub mtime: i64,
}

pub struct Device {
    dev: IPortableDevice,
    content: IPortableDeviceContent,
    props: IPortableDeviceProperties,
    res: IPortableDeviceResources,
    keys: IPortableDeviceKeyCollection,
}

// SAFETY: the objects come from PortableDeviceFTM, which WPD documents as free-threaded: any thread of the
// multithreaded apartment can call them. Each thread that calls them joins the apartment first (com()).
unsafe impl Send for Device {}
unsafe impl Sync for Device {}

impl Drop for Device {
    fn drop(&mut self) {
        let _ = unsafe { self.dev.Close() };
    }
}

/// A file's data from a device.
pub struct Stream(IStream);
// SAFETY: as for Device: a stream of a free-threaded device, read on threads that joined the apartment.
unsafe impl Send for Stream {}

impl io::Read for Stream {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        com();
        let mut got = 0u32;
        let n = buf.len().min(u32::MAX as usize) as u32;
        let hr = unsafe { self.0.Read(buf.as_mut_ptr().cast(), n, Some(&mut got)) };
        if hr.is_err() {
            return Err(err(hr.into()));
        }
        Ok(got as usize)
    }
}

const KEYS: [PROPERTYKEY; 5] =
    [WPD_OBJECT_ORIGINAL_FILE_NAME, WPD_OBJECT_NAME, WPD_OBJECT_CONTENT_TYPE, WPD_OBJECT_SIZE, WPD_OBJECT_DATE_MODIFIED];

fn values() -> io::Result<IPortableDeviceValues> {
    unsafe { CoCreateInstance(&PortableDeviceValues, None, CLSCTX_INPROC_SERVER).map_err(err) }
}

pub fn open(pnp_id: &str) -> io::Result<Device> {
    com();
    unsafe {
        let dev: IPortableDevice = CoCreateInstance(&PortableDeviceFTM, None, CLSCTX_INPROC_SERVER).map_err(err)?;
        let info = values()?;
        info.SetStringValue(&WPD_CLIENT_NAME, &HSTRING::from("Conqueror")).map_err(err)?;
        info.SetUnsignedIntegerValue(&WPD_CLIENT_MAJOR_VERSION, 1).map_err(err)?;
        dev.Open(&HSTRING::from(pnp_id), &info).map_err(err)?;
        let content = dev.Content().map_err(err)?;
        let props = content.Properties().map_err(err)?;
        let res = content.Transfer().map_err(err)?;
        let keys: IPortableDeviceKeyCollection =
            CoCreateInstance(&PortableDeviceKeyCollection, None, CLSCTX_INPROC_SERVER).map_err(err)?;
        for k in &KEYS {
            keys.Add(k).map_err(err)?;
        }
        Ok(Device { dev, content, props, res, keys })
    }
}

/// An OLE automation date (days since 1899-12-30) in milliseconds since 1970.
fn ole_ms(d: f64) -> i64 {
    if d <= 0.0 {
        return 0;
    }
    ((d - 25569.0) * 86_400_000.0) as i64
}

impl Device {
    /// The id of the device object, the parent of the storages.
    pub const ROOT: &'static str = "DEVICE";

    pub fn info(&self, id: &str) -> io::Result<Obj> {
        com();
        unsafe {
            let v = self.props.GetValues(&HSTRING::from(id), &self.keys).map_err(err)?;
            let mut name = v.GetStringValue(&WPD_OBJECT_ORIGINAL_FILE_NAME).map(take).unwrap_or_default();
            if name.is_empty() {
                name = v.GetStringValue(&WPD_OBJECT_NAME).map(take).unwrap_or_default();
            }
            let kind = v.GetGuidValue(&WPD_OBJECT_CONTENT_TYPE).unwrap_or(GUID::zeroed());
            let dir = kind == WPD_CONTENT_TYPE_FOLDER || kind == WPD_CONTENT_TYPE_FUNCTIONAL_OBJECT;
            let size = if dir { 0 } else { v.GetUnsignedLargeIntegerValue(&WPD_OBJECT_SIZE).unwrap_or(0) };
            let mut mtime = 0;
            if let Ok(mut pv) = v.GetValue(&WPD_OBJECT_DATE_MODIFIED) {
                if pv.Anonymous.Anonymous.vt == VT_DATE {
                    mtime = ole_ms(pv.Anonymous.Anonymous.Anonymous.date);
                }
                let _ = PropVariantClear(&mut pv);
            }
            Ok(Obj { id: id.to_string(), name, dir, size, mtime })
        }
    }

    pub fn children(&self, parent: &str) -> io::Result<Vec<Obj>> {
        com();
        let mut ids = Vec::new();
        unsafe {
            let e = self.content.EnumObjects(0, &HSTRING::from(parent), None).map_err(err)?;
            loop {
                let mut batch = [PWSTR::null(); 64];
                let mut got = 0u32;
                let hr = e.Next(&mut batch, &mut got);
                for p in batch.iter().take(got as usize) {
                    ids.push(take(*p));
                }
                if hr.is_err() {
                    return Err(err(hr.into()));
                }
                if got == 0 || hr.0 == 1 {
                    break; // S_FALSE: the last batch
                }
            }
        }
        ids.iter().map(|id| self.info(id)).collect()
    }

    pub fn read(&self, id: &str) -> io::Result<Stream> {
        com();
        unsafe {
            let mut optimal = 0u32;
            let mut s: Option<IStream> = None;
            self.res
                .GetStream(&HSTRING::from(id), &WPD_RESOURCE_DEFAULT, STGM_READ.0, &mut optimal, &mut s)
                .map_err(err)?;
            s.map(Stream).ok_or_else(|| io::Error::other("The device gave no data."))
        }
    }

    /// Makes a file in parent from src (size bytes); the new object's id.
    pub fn create_file(&self, parent: &str, name: &str, size: u64, src: &mut dyn io::Read) -> io::Result<String> {
        com();
        unsafe {
            let v = values()?;
            let n = HSTRING::from(name);
            v.SetStringValue(&WPD_OBJECT_PARENT_ID, &HSTRING::from(parent)).map_err(err)?;
            v.SetStringValue(&WPD_OBJECT_ORIGINAL_FILE_NAME, &n).map_err(err)?;
            v.SetStringValue(&WPD_OBJECT_NAME, &n).map_err(err)?;
            v.SetUnsignedLargeIntegerValue(&WPD_OBJECT_SIZE, size).map_err(err)?;
            v.SetGuidValue(&WPD_OBJECT_CONTENT_TYPE, &WPD_CONTENT_TYPE_GENERIC_FILE).map_err(err)?;
            v.SetGuidValue(&WPD_OBJECT_FORMAT, &WPD_OBJECT_FORMAT_UNSPECIFIED).map_err(err)?;
            let mut stream: Option<IStream> = None;
            let mut optimal = 0u32;
            let mut cookie = PWSTR::null();
            self.content.CreateObjectWithPropertiesAndData(&v, &mut stream, &mut optimal, &mut cookie).map_err(err)?;
            let _ = take(cookie);
            let stream = stream.ok_or_else(|| io::Error::other("The device gave no stream for the new file."))?;
            let mut buf = vec![0u8; (optimal as usize).clamp(64 << 10, 1 << 20)];
            loop {
                let got = src.read(&mut buf)?;
                if got == 0 {
                    break;
                }
                let mut at = 0;
                while at < got {
                    let mut wrote = 0u32;
                    let hr = stream.Write(buf[at..got].as_ptr().cast(), (got - at) as u32, Some(&mut wrote));
                    if hr.is_err() {
                        let _ = stream.Revert();
                        return Err(err(hr.into()));
                    }
                    if wrote == 0 {
                        let _ = stream.Revert();
                        return Err(io::Error::other("The device took no data."));
                    }
                    at += wrote as usize;
                }
            }
            stream.Commit(STGC_DEFAULT).map_err(err)?;
            let ds: IPortableDeviceDataStream = windows::core::Interface::cast(&stream).map_err(err)?;
            Ok(take(ds.GetObjectID().map_err(err)?))
        }
    }

    pub fn mkdir(&self, parent: &str, name: &str) -> io::Result<String> {
        com();
        unsafe {
            let v = values()?;
            let n = HSTRING::from(name);
            v.SetStringValue(&WPD_OBJECT_PARENT_ID, &HSTRING::from(parent)).map_err(err)?;
            v.SetStringValue(&WPD_OBJECT_ORIGINAL_FILE_NAME, &n).map_err(err)?;
            v.SetStringValue(&WPD_OBJECT_NAME, &n).map_err(err)?;
            v.SetGuidValue(&WPD_OBJECT_CONTENT_TYPE, &WPD_CONTENT_TYPE_FOLDER).map_err(err)?;
            let mut id = PWSTR::null();
            self.content.CreateObjectWithPropertiesOnly(&v, &mut id).map_err(err)?;
            Ok(take(id))
        }
    }

    /// A collection with one object id.
    fn one(id: &str) -> io::Result<IPortableDevicePropVariantCollection> {
        unsafe {
            let c: IPortableDevicePropVariantCollection =
                CoCreateInstance(&PortableDevicePropVariantCollection, None, CLSCTX_INPROC_SERVER).map_err(err)?;
            let wide: Vec<u16> = id.encode_utf16().chain(std::iter::once(0)).collect();
            let mut pv = PROPVARIANT::default();
            (*pv.Anonymous.Anonymous).vt = VT_LPWSTR;
            (*pv.Anonymous.Anonymous).Anonymous.pwszVal = PWSTR(wide.as_ptr() as *mut u16);
            // Add copies the value; pv still points at `wide`, so it is not cleared.
            c.Add(&pv).map_err(err)?;
            Ok(c)
        }
    }

    pub fn delete(&self, id: &str, recursive: bool) -> io::Result<()> {
        com();
        let opt = if recursive { PORTABLE_DEVICE_DELETE_WITH_RECURSION } else { PORTABLE_DEVICE_DELETE_NO_RECURSION };
        let ids = Self::one(id)?;
        unsafe { self.content.Delete(opt.0 as u32, &ids, std::ptr::null_mut()).map_err(err) }
    }

    pub fn rename(&self, id: &str, name: &str) -> io::Result<()> {
        com();
        unsafe {
            let v = values()?;
            let n = HSTRING::from(name);
            v.SetStringValue(&WPD_OBJECT_ORIGINAL_FILE_NAME, &n).map_err(err)?;
            let _ = v.SetStringValue(&WPD_OBJECT_NAME, &n);
            let results = self.props.SetValues(&HSTRING::from(id), &v).map_err(err)?;
            // SetValues succeeds when only some values were set: the file name must be one of them.
            if let Ok(mut pv) = results.GetValue(&WPD_OBJECT_ORIGINAL_FILE_NAME) {
                let failed = pv.Anonymous.Anonymous.vt.0 == 10; // VT_ERROR: this value was not set
                let _ = PropVariantClear(&mut pv);
                if failed {
                    return Err(io::Error::new(io::ErrorKind::Unsupported, "The device does not rename items."));
                }
            }
            Ok(())
        }
    }

    pub fn move_to(&self, id: &str, folder: &str) -> io::Result<()> {
        com();
        let ids = Self::one(id)?;
        unsafe { self.content.Move(&ids, &HSTRING::from(folder), std::ptr::null_mut()).map_err(err) }
    }
}

