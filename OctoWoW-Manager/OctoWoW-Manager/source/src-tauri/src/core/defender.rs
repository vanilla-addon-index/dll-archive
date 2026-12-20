//! Read-only notifications for DLLs removed from the selected client.
use std::path::Path;

#[derive(serde::Serialize)]
pub struct Removal {
    id: String,
    file: String,
}

#[cfg(not(windows))]
pub fn missing_dlls(_: &Path) -> Vec<Removal> {
    Vec::new()
}

#[cfg(any(windows, test))]
fn field<'a>(xml: &'a str, key: &str) -> Option<&'a str> {
    // EvtRenderEventXml emits named Data elements, independent of the display language.
    let value = xml
        .split_once(&format!("<Data Name='{key}'>"))
        .or_else(|| xml.split_once(&format!("<Data Name=\"{key}\">")))?;
    Some(value.1.split_once("</Data>")?.0)
}

#[cfg(any(windows, test))]
fn collect(root: &Path, xml: &str, out: &mut Vec<Removal>) {
    // Event 1117 can also mean Allow or Block. Only quarantine (2) and remove (3)
    // with a successful result establish that Defender took a file away.
    if !matches!(field(xml, "Action ID"), Some("2" | "3"))
        || !matches!(field(xml, "Error Code"), Some("0x00000000" | "0"))
    {
        return;
    }
    let Some((_, record)) = xml.split_once("<EventRecordID>") else {
        return;
    };
    let Some((id, _)) = record.split_once("</EventRecordID>") else {
        return;
    };
    let Some(paths) = field(xml, "Path") else {
        return;
    };
    let paths = paths.replace("&apos;", "'").replace("&amp;", "&");
    for entry in paths.split(';') {
        let Some(raw) = entry.trim().strip_prefix("file:_") else {
            continue;
        };
        let path = Path::new(raw);
        let Some(name) = path.file_name().and_then(|v| v.to_str()) else {
            continue;
        };
        if !name.to_ascii_lowercase().ends_with(".dll")
            || name.contains(':')
            || !path.parent().is_some_and(|p| {
                p.as_os_str()
                    .eq_ignore_ascii_case(root.components().as_path().as_os_str())
            })
            || out.iter().any(|r| r.file.eq_ignore_ascii_case(name))
            || !matches!(root.join(name).try_exists(), Ok(false))
            || root.join(format!("{name}.off")).exists()
        {
            continue;
        }
        out.push(Removal {
            id: id.to_owned(),
            file: name.to_owned(),
        });
    }
}

#[cfg(windows)]
pub fn missing_dlls(root: &Path) -> Vec<Removal> {
    let mut out = Vec::new();
    if root.is_absolute() && root.is_dir() {
        recent_events(|xml| collect(root, xml, &mut out));
    }
    out
}

#[cfg(windows)]
fn recent_events(mut visit: impl FnMut(&str)) {
    use windows_sys::{core::w, Win32::System::EventLog::*};
    // A missing or inaccessible log must never interrupt client operations.
    // SAFETY: All handles stay on the calling thread. EvtNext returns at most one
    // handle per call. The UTF-16 buffer capacity is passed in bytes.
    unsafe {
        let query = EvtQuery(
            0,
            w!("Microsoft-Windows-Windows Defender/Operational"),
            w!("*[System[EventID=1117 and TimeCreated[timediff(@SystemTime) <= 604800000]]]"),
            EvtQueryChannelPath | EvtQueryReverseDirection,
        );
        if query == 0 {
            return;
        }
        let mut buf = vec![0u16; 65536];
        for _ in 0..128 {
            let (mut event, mut count) = (0, 0);
            if EvtNext(query, 1, &mut event, 100, 0, &mut count) == 0 || count == 0 {
                break;
            }
            let (mut used, mut props) = (0, 0);
            let ok = EvtRender(
                0,
                event,
                EvtRenderEventXml,
                (buf.len() * 2) as u32,
                buf.as_mut_ptr().cast(),
                &mut used,
                &mut props,
            );
            EvtClose(event);
            if ok != 0 {
                visit(&String::from_utf16_lossy(&buf[..used as usize / 2]));
            }
        }
        EvtClose(query);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_report_confirmed_missing_client_dlls() {
        let temp =
            super::super::util::scratch_dir(&std::env::temp_dir(), "notification-test").unwrap();
        let root = temp.join("WoW & Mods");
        std::fs::create_dir(&root).unwrap();
        let event = |file: &str, action: u32, result: &str| {
            let path = root.join(file).to_string_lossy().replace('&', "&amp;");
            format!("<EventRecordID>21</EventRecordID><Data Name='Path'>file:_{path}</Data><Data Name='Action ID'>{action}</Data><Data Name='Error Code'>{result}</Data>")
        };
        let mut out = Vec::new();
        std::fs::write(root.join("disabled.dll.off"), []).unwrap();
        for name in [
            "releases.tmp",
            "Data/other.dll",
            "../other.dll",
            "disabled.dll",
        ] {
            collect(&root, &event(name, 2, "0x00000000"), &mut out);
        }
        collect(&root, &event("custom.dll", 6, "0x00000000"), &mut out);
        collect(&root, &event("custom.dll", 2, "0x80070005"), &mut out);
        assert!(out.is_empty());
        let removed = event("custom.dll", 3, "0x00000000");
        collect(&root.join(""), &removed, &mut out);
        assert_eq!(out.len(), 1);
        collect(&root, &removed, &mut out);
        collect(&root, &event("SuperWoWhook.dll", 2, "0x00000000"), &mut out);
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].file, "custom.dll");
        assert_eq!(out[1].file, "SuperWoWhook.dll");
        std::fs::write(root.join("custom.dll"), []).unwrap();
        out.clear();
        collect(&root, &removed, &mut out);
        assert!(out.is_empty());
        std::fs::remove_dir_all(temp).unwrap();
    }

    #[cfg(windows)]
    #[test]
    #[ignore = "requires a recent local Defender action"]
    fn live_defender_event_fields() {
        let mut found = false;
        recent_events(|xml| {
            found |= field(xml, "Path").is_some_and(|v| v.contains("file:_"))
                && field(xml, "Action ID").is_some()
                && field(xml, "Error Code").is_some()
                && xml.contains("<EventRecordID>");
        });
        assert!(found);
    }
}
