//! The version data of ConquerorRemote.exe: its Properties sheet and its row in Task Manager. The values come from
//! `../src/version.rc.in`, the template of the C programs, and from the version and the copyright line in
//! `../CMakeLists.txt`. This script writes the compiled resource (`.res`) itself, so a build needs no `rc.exe` and no
//! more crates. The MSVC linker reads the file. Other systems have no version data.

use std::path::PathBuf;

const TARGET: &str = "ConquerorRemote";
const DESCRIPTION: &str = "Conqueror network and remote locations";

fn main() {
    let template = "../src/version.rc.in";
    let cmake = "../CMakeLists.txt";
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed={template}");
    println!("cargo:rerun-if-changed={cmake}");
    let env = |k: &str| std::env::var(k).unwrap_or_default();
    if env("CARGO_CFG_TARGET_OS") != "windows" || env("CARGO_CFG_TARGET_ENV") != "msvc" {
        return;
    }
    let read = |p: &str| std::fs::read_to_string(p).unwrap_or_else(|e| panic!("{p}: {e}"));
    let cmake_text = read(cmake);
    let after = |mark: &str, end: char| {
        let rest = cmake_text.split_once(mark).unwrap_or_else(|| panic!("{cmake}: no `{mark}`")).1;
        rest.split(end).next().unwrap_or_default().trim().to_string()
    };
    let version = after("project(Conqueror VERSION ", ' ');
    let copyright = after("set(CONQUEROR_COPYRIGHT \"", '"');
    let numbers: Vec<u16> = version.split('.').map(|n| n.parse().unwrap_or_else(|_| panic!("{cmake}: version {version}"))).collect();
    assert_eq!(numbers.len(), 3, "{cmake}: version {version} has not three numbers");

    // Each line `VALUE "name", "value"` of the template.
    let strings: Vec<(String, String)> = read(template)
        .lines()
        .filter_map(|l| l.trim().strip_prefix("VALUE \""))
        .filter_map(|l| {
            let (name, rest) = l.split_once('"')?;
            let value = rest.trim_start_matches([',', ' ']).strip_prefix('"')?.rsplit_once('"')?.0;
            let value = value
                .replace("@description@", DESCRIPTION)
                .replace("@target@", TARGET)
                .replace("@PROJECT_VERSION@", &version)
                .replace("@CONQUEROR_COPYRIGHT@", &copyright);
            assert!(!value.contains('@'), "{template}: {name} has a value that build.rs does not know: {value}");
            Some((name.to_string(), value))
        })
        .collect();
    assert!(strings.iter().any(|(n, _)| n == "ProductName"), "{template}: no ProductName");

    let out = PathBuf::from(env("OUT_DIR")).join("version.res");
    std::fs::write(&out, res_file(&version_info(&numbers, &strings))).unwrap_or_else(|e| panic!("{}: {e}", out.display()));
    println!("cargo:rustc-link-arg-bins={}", out.display());
}

fn wide(s: &str) -> Vec<u8> {
    s.encode_utf16().chain([0]).flat_map(u16::to_le_bytes).collect()
}

fn pad(b: &mut Vec<u8>) {
    b.resize(b.len().div_ceil(4) * 4, 0);
}

/// One block of the version data: its length, the length of its value, its kind (1: text), its name, the value and
/// the blocks in it. Each part starts at a multiple of 4 bytes.
fn block(name: &str, text: bool, value: &[u8], value_len: usize, children: &[Vec<u8>]) -> Vec<u8> {
    let mut b = vec![0, 0];
    b.extend((value_len as u16).to_le_bytes());
    b.extend(u16::from(text).to_le_bytes());
    b.extend(wide(name));
    pad(&mut b);
    b.extend(value);
    for c in children {
        pad(&mut b);
        b.extend(c);
    }
    let len = b.len() as u16;
    b[..2].copy_from_slice(&len.to_le_bytes());
    b
}

fn version_info(v: &[u16], strings: &[(String, String)]) -> Vec<u8> {
    let high = u32::from(v[0]) << 16 | u32::from(v[1]);
    let low = u32::from(v[2]) << 16;
    // VS_FIXEDFILEINFO: signature, structure version, file and product version, flags mask, flags, VOS_NT_WINDOWS32,
    // VFT_APP, subtype and date.
    let fixed: Vec<u8> = [0xFEEF_04BD, 0x0001_0000, high, low, high, low, 0x3F, 0, 0x0004_0004, 1, 0, 0, 0]
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect();
    let values: Vec<Vec<u8>> = strings
        .iter()
        .map(|(name, value)| {
            let w = wide(value);
            block(name, true, &w, w.len() / 2, &[])
        })
        .collect();
    let table = block("040904b0", true, &[], 0, &values);
    let translation: Vec<u8> = [0x0409u16, 1200].into_iter().flat_map(u16::to_le_bytes).collect();
    let children = [
        block("StringFileInfo", true, &[], 0, &[table]),
        block("VarFileInfo", true, &[], 0, &[block("Translation", false, &translation, 4, &[])]),
    ];
    block("VS_VERSION_INFO", false, &fixed, fixed.len(), &children)
}

/// A `.res` file with one resource: the empty first entry that the format needs, then RT_VERSION 1 in US English.
fn res_file(data: &[u8]) -> Vec<u8> {
    let header = |b: &mut Vec<u8>, size: usize, kind: u16, name: u16, flags: u16, language: u16| {
        b.extend((size as u32).to_le_bytes());
        b.extend(32u32.to_le_bytes()); // the size of this header
        for x in [0xFFFF, kind, 0xFFFF, name] {
            b.extend(x.to_le_bytes());
        }
        b.extend(0u32.to_le_bytes()); // data version
        b.extend(flags.to_le_bytes());
        b.extend(language.to_le_bytes());
        b.extend([0; 8]); // version and characteristics
    };
    let mut b = Vec::new();
    header(&mut b, 0, 0, 0, 0, 0);
    header(&mut b, data.len(), 16, 1, 0x0030, 0x0409);
    b.extend(data);
    pad(&mut b);
    b
}
