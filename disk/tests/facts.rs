//! The facts, the check of a file system and the events of the system log: all the parts that need no disk.
use conqueror_disk::check::{chkdsk_result, fsck_result, Lines};
use conqueror_disk::events::{cut, journal_line, names, record, unix_time, DiskNames};
use conqueror_disk::facts::{pcie, usb, Facts};

#[test]
fn link_speeds() {
    let mut f = Facts::default();
    pcie(&mut f, Some((4, 4)), Some((4, 4)));
    assert_eq!((f.now.as_deref(), f.slow.as_deref()), (Some("PCIe 4.0 x4"), None));
    pcie(&mut f, Some((3, 2)), Some((4, 4)));
    assert!(f.slow.unwrap().contains("lanes"));
    let mut f = Facts::default();
    pcie(&mut f, Some((0, 99)), None);
    assert_eq!((f.now, f.max, f.slow), (None, None, None));

    let mut f = Facts::default();
    usb(&mut f, 2, false, true, false, false);
    assert_eq!((f.now.as_deref(), f.max.as_deref()), (Some("USB 480 Mb/s"), Some("USB 5 Gb/s")));
    assert!(f.slow.unwrap().contains("another port"));
    let mut f = Facts::default();
    usb(&mut f, 2, false, false, false, false);
    assert_eq!((f.max.as_deref(), f.slow.clone()), (Some("USB 480 Mb/s"), None));
    let json = Facts::default().json();
    assert!(json["link"]["slow"].is_null() && json["rpm"].is_null() && json["hpa"].is_null());
}

#[test]
fn lines_of_a_check() {
    let mut l = Lines::default();
    assert_eq!(l.push("Stage 1\r\n 10 percent\r 50 perc"), ["Stage 1"]);
    assert_eq!(l.push("ent\r100 percent\r\n\r\n"), ["100 percent"]);
    assert_eq!(l.push("last"), [] as [&str; 0]);
    assert_eq!(l.end().as_deref(), Some("last"));
    assert_eq!(l.end(), None);
    let mut l = Lines::default();
    assert!(l.push(&"5 percent\r".repeat(2000)).is_empty());
    assert_eq!(l.end().as_deref(), Some("5 percent"));
}

#[test]
fn results_of_a_check() {
    assert_eq!(chkdsk_result(Some(0), true), "ok");
    assert_eq!(chkdsk_result(Some(2), false), "errors");
    assert_eq!(chkdsk_result(Some(3), true), "errors");
    assert_eq!(chkdsk_result(Some(3), false), "unknown");
    assert_eq!(chkdsk_result(Some(1), true), "unknown");
    assert_eq!(chkdsk_result(None, true), "unknown");
    assert_eq!(fsck_result("ext4", Some(4)), "errors");
    assert_eq!(fsck_result("ext4", Some(8)), "unknown");
    assert_eq!(fsck_result("vfat", Some(1)), "errors");
}

const XML: &str = "<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><Provider Name='disk'/>\
<EventID Qualifiers='32772'>153</EventID><Level>3</Level><TimeCreated SystemTime='2026-01-02T10:20:30.1234567Z'/></System>\
<EventData><Data>\\Device\\Harddisk1\\DR1</Data><Data Name='DriveName'>C: &amp; more</Data><Data/></EventData></Event>";

#[test]
fn a_windows_event() {
    let r = record(XML).unwrap();
    assert_eq!((r.source.as_str(), r.code, r.level, r.time), ("disk", 153, 3, 1_767_349_230));
    assert_eq!(r.data.len(), 3);
    assert_eq!(r.data[1], ("DriveName".to_string(), "C: & more".to_string()));
    let disk = |number, volumes: &[&str]| DiskNames { number, volumes: volumes.iter().map(|v| v.to_string()).collect() };
    assert!(disk(1, &[]).matches(&r, ""));
    assert!(!disk(2, &[]).matches(&r, ""));
    assert!(disk(2, &["C:"]).matches(&r, ""));
    assert!(disk(3, &[]).matches(&r, "was retried for Disk 3 (PDO name: x)"));
    assert!(!disk(3, &[]).matches(&r, "for Disk 30"));
    for n in 0..XML.len() {
        let _ = record(&XML[..n]);
    }
}

#[test]
fn texts_and_times() {
    assert!(names("\\Device\\HarddiskVolume3 is healthy", "\\Device\\HarddiskVolume3"));
    assert!(!names("\\Device\\HarddiskVolume34", "\\Device\\HarddiskVolume3"));
    assert!(names("I/O error, dev sda, sector 1", "sda"));
    assert!(!names("dev sdaa", "sda"));
    assert!(!names("anything", ""));
    assert_eq!(unix_time("1970-01-01T00:00:00Z"), Some(0));
    assert_eq!(unix_time("2000-03-01T00:00:00Z"), Some(951_868_800));
    assert_eq!(unix_time("2000-13-01T00:00:00Z"), None);
    assert_eq!(unix_time("bad"), None);
    assert_eq!(cut(&"é ".repeat(600)).chars().count(), 400);
}

#[test]
fn a_line_of_the_journal() {
    let devices = vec!["sda".to_string(), "sda1".to_string()];
    let line = r#"{"MESSAGE":"I/O error, dev sda, sector 5","PRIORITY":"3","__REALTIME_TIMESTAMP":"1767349230000000"}"#;
    let e = journal_line(line, &devices).unwrap();
    assert_eq!((e.level, e.time, e.source.as_str()), ("error", 1_767_349_230, "kernel"));
    assert!(journal_line(line, &["sdb".to_string()]).is_none());
    assert!(journal_line("{", &devices).is_none());
    assert!(journal_line(r#"{"MESSAGE":[1,2]}"#, &devices).is_none());
}
