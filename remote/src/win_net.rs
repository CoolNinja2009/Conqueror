//! The network adapters of Windows, for the start over the network. A second module with `unsafe` (see lib.rs): it
//! reads only.

use std::net::Ipv4Addr;

use windows::Win32::Networking::NetworkListManager::{INetworkConnection, INetworkListManager, NetworkListManager, NLM_NETWORK_CATEGORY_PUBLIC};
use windows::Win32::System::Com::{CoCreateInstance, CoInitializeEx, CLSCTX_ALL, COINIT_MULTITHREADED};
use windows_sys::Win32::Foundation::{ERROR_BUFFER_OVERFLOW, NO_ERROR};
use windows_sys::Win32::NetworkManagement::IpHelper::{
    GetAdaptersAddresses, GAA_FLAG_SKIP_ANYCAST, GAA_FLAG_SKIP_DNS_SERVER, GAA_FLAG_SKIP_MULTICAST, IP_ADAPTER_ADDRESSES_LH,
};
use windows_sys::Win32::Networking::WinSock::{AF_INET, SOCKADDR_IN};

use crate::netboot::Adapter;

/// The GUIDs of the adapters whose network Windows calls private or domain. Empty when Windows can not tell.
fn trusted() -> Vec<u128> {
    let mut out = Vec::new();
    // SAFETY: COM calls on this thread, after CoInitializeEx; each interface is a counted reference that the
    // `windows` crate releases. `Next` gets a slice of one element and a pointer to a local count.
    unsafe {
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
        let Ok(nlm) = CoCreateInstance::<_, INetworkListManager>(&NetworkListManager, None, CLSCTX_ALL) else { return out };
        let Ok(list) = nlm.GetNetworkConnections() else { return out };
        loop {
            let mut one: [Option<INetworkConnection>; 1] = [None];
            let mut fetched = 0u32;
            if list.Next(&mut one, Some(&mut fetched)).is_err() || fetched == 0 {
                return out;
            }
            let Some(c) = one[0].take() else { continue };
            let public = c.GetNetwork().and_then(|n| n.GetCategory()).map(|k| k == NLM_NETWORK_CATEGORY_PUBLIC);
            if let (Ok(false), Ok(id)) = (public, c.GetAdapterId()) {
                out.push(id.to_u128());
            }
        }
    }
}

/// Each IPv4 address of each adapter that is up.
pub fn adapters() -> Vec<Adapter> {
    let trusted = trusted();
    let flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    let mut size = 32u32 << 10;
    let mut buf: Vec<u64> = Vec::new();
    for _ in 0..3 {
        buf = vec![0u64; (size as usize).div_ceil(8)];
        // SAFETY: buf is aligned for the structure and has `size` bytes or more.
        let r = unsafe { GetAdaptersAddresses(u32::from(AF_INET), flags, std::ptr::null(), buf.as_mut_ptr().cast(), &mut size) };
        match r {
            NO_ERROR => break,
            ERROR_BUFFER_OVERFLOW => buf.clear(),
            _ => return Vec::new(),
        }
    }
    let mut out = Vec::new();
    if buf.is_empty() {
        return out;
    }
    let mut a = buf.as_ptr().cast::<IP_ADAPTER_ADDRESSES_LH>();
    // SAFETY: the call above filled a linked list inside buf; each pointer is NULL or points into it, and the
    // strings end with a NUL. Type 24 is the loopback; OperStatus 1 is "up".
    unsafe {
        while !a.is_null() {
            let it = &*a;
            a = it.Next;
            if it.OperStatus != 1 || it.IfType == 24 || it.AdapterName.is_null() || it.FriendlyName.is_null() {
                continue;
            }
            let id = std::ffi::CStr::from_ptr(it.AdapterName.cast()).to_string_lossy();
            let id: String = id.chars().filter(char::is_ascii_hexdigit).collect();
            let private = u128::from_str_radix(&id, 16).is_ok_and(|g| trusted.contains(&g));
            let mut n = 0;
            while *it.FriendlyName.add(n) != 0 && n < 200 {
                n += 1;
            }
            let name = String::from_utf16_lossy(std::slice::from_raw_parts(it.FriendlyName, n)).replace(['\t', '\n', '\r'], " ");
            let mut u = it.FirstUnicastAddress;
            while !u.is_null() {
                let addr = &*u;
                u = addr.Next;
                let sa = addr.Address.lpSockaddr.cast::<SOCKADDR_IN>();
                if sa.is_null() || (*sa).sin_family != AF_INET || addr.OnLinkPrefixLength == 0 || addr.OnLinkPrefixLength > 32 {
                    continue;
                }
                let ip = Ipv4Addr::from((*sa).sin_addr.S_un.S_addr.to_ne_bytes());
                let mask = Ipv4Addr::from(u32::MAX << (32 - u32::from(addr.OnLinkPrefixLength)));
                out.push(Adapter { ip, mask, name: name.clone(), private });
            }
        }
    }
    out
}
