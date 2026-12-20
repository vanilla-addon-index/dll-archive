use crate::config::Settings;
use serde::{Deserialize, Serialize};
use sha1::{Digest, Sha1};
use std::{collections::BTreeMap, path::Path};

#[derive(Default, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Inventory {
    pub installed: BTreeMap<String, Option<String>>,
}

#[derive(Default, Serialize)]
pub struct UpstreamCheck {
    pub unknown: Vec<String>,
    pub latest: BTreeMap<String, String>,
    pub installed: BTreeMap<String, String>,
    pub updates: BTreeMap<String, String>,
}

#[derive(Serialize, Deserialize)]
struct Receipt {
    hash: String,
    version: String,
    #[serde(default)]
    revision: String,
}

fn hash(bytes: &[u8]) -> String {
    super::torrent::hex(&Sha1::digest(bytes))
}

fn receipt_path(root: &Path, file: &str) -> std::path::PathBuf {
    root.join(".octowow-mods").join("dll-versions").join(format!("{file}.json"))
}

pub fn compare(root: &Path, file: &str, bytes: &[u8], revision: &str, tag: &str) -> Option<bool> {
    if let Some(same) = matches_blob(bytes, revision) {
        return Some(same);
    }
    let (version, installed_revision) = installed_version(root, file, bytes)?;
    if !revision.is_empty() && !installed_revision.is_empty() {
        return Some(installed_revision == revision);
    }
    let normalize = |text: &str| {
        let mut parts = text
            .trim_start_matches(['v', 'V'])
            .split('.')
            .map(str::to_string)
            .collect::<Vec<_>>();
        while parts.last().is_some_and(|n| n == "0") {
            parts.pop();
        }
        parts
    };
    Some(normalize(&version) == normalize(tag))
}

pub fn matches_blob(bytes: &[u8], revision: &str) -> Option<bool> {
    let id = revision.strip_prefix("blob:")?;
    let mut digest = Sha1::new();
    digest.update(format!("blob {}\0", bytes.len()).as_bytes());
    digest.update(bytes);
    Some(super::torrent::hex(&digest.finalize()) == id)
}

/// Trust the recorded release only while the DLL still matches its receipt.
/// Manually installed DLLs may have a version, but no known upstream revision.
fn installed_version(root: &Path, file: &str, bytes: &[u8]) -> Option<(String, String)> {
    let fingerprint = hash(bytes);
    if let Some(receipt) = std::fs::read(receipt_path(root, file))
        .ok()
        .and_then(|data| serde_json::from_slice::<Receipt>(&data).ok())
        .filter(|r| r.hash == fingerprint)
    {
        return Some((receipt.version, receipt.revision));
    }
    let version = legacy_version(file, &fingerprint).map(str::to_owned).or_else(|| file_version(bytes))?;
    Some((version, String::new()))
}

pub fn record(root: &Path, file: &str, bytes: &[u8], version: &str, revision: &str) -> std::io::Result<()> {
    let path = receipt_path(root, file);
    std::fs::create_dir_all(path.parent().unwrap())?;
    let tmp = path.with_extension("tmp");
    std::fs::write(
        &tmp,
        serde_json::to_vec(&Receipt {
            hash: hash(bytes),
            version: version.into(),
            revision: revision.into(),
        })?,
    )?;
    std::fs::rename(tmp, path)
}

// Read the fixed version resource used by Windows DLLs on any Manager platform.
fn file_version(bytes: &[u8]) -> Option<String> {
    const KEY: &[u8] = b"V\0S\0_\0V\0E\0R\0S\0I\0O\0N\0_\0I\0N\0F\0O\0\0\0";
    fn word(bytes: &[u8], offset: usize) -> Option<u32> {
        Some(u32::from_le_bytes(bytes.get(offset..offset + 4)?.try_into().ok()?))
    }
    for (offset, key) in bytes.windows(KEY.len()).enumerate() {
        if key != KEY || offset < 6 || bytes[offset - 4..offset] != [52, 0, 0, 0] {
            continue;
        }
        let fixed = (offset + KEY.len() + 3) & !3;
        if word(bytes, fixed) != Some(0xfeef04bd) {
            continue;
        }
        let major_minor = word(bytes, fixed + 8)?;
        let patch_build = word(bytes, fixed + 12)?;
        if major_minor == 0 && patch_build == 0 {
            continue;
        }
        let mut version = format!("{}.{}.{}", major_minor >> 16, major_minor & 0xffff, patch_build >> 16);
        if patch_build & 0xffff != 0 {
            version.push_str(&format!(".{}", patch_build & 0xffff));
        }
        return Some(version);
    }
    None
}

pub fn inspect(settings: &Settings) -> Inventory {
    let mut result = Inventory::default();
    if settings.wow_dir.is_empty() {
        return result;
    }
    let root = Path::new(&settings.wow_dir);
    let catalog = super::plugins::catalog();
    for name in catalog
        .iter()
        .map(|p| p.file)
        .chain(settings.custom_plugins.keys().map(String::as_str))
    {
        if name.contains(['/', '\\', ':']) || !name.to_ascii_lowercase().ends_with(".dll") {
            continue;
        }
        let Ok(bytes) = std::fs::read(root.join(name)) else {
            continue;
        };
        let version = installed_version(root, name, &bytes).map(|(version, _)| version);
        result.installed.insert(name.into(), version);
    }
    result
}

fn legacy_version(file: &str, fingerprint: &str) -> Option<&'static str> {
    (file == "nampower.dll" && fingerprint == "cfc0ce1bacfc2b20998010e86c2c8a8f351e8a39")
        .then_some("4.6.1 99d8d36 brues-code fix")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn metadata_comparison_does_not_guess_unknown_versions() {
        let root = crate::core::util::scratch_dir(&std::env::temp_dir(), "compare-test").unwrap();
        assert_eq!(compare(&root, "a.dll", b"manual", "release", "v2.0"), None);
        record(&root, "a.dll", b"manual", "2.0.0", "").unwrap();
        assert_eq!(compare(&root, "a.dll", b"manual", "release", "v2.0"), Some(true));
        assert_eq!(compare(&root, "a.dll", b"manual", "release", "v2.1"), Some(false));
        assert_eq!(matches_blob(b"", "blob:e69de29bb2d1d6434b8b29ae775ad8c2e48c5391"), Some(true));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn installed_versions_follow_the_bytes() {
        let root = crate::core::util::scratch_dir(&std::env::temp_dir(), "dll-version-test").unwrap();
        let settings = Settings {
            wow_dir: root.to_string_lossy().into_owned(),
            ..Settings::default()
        };
        let file = "nampower.dll";
        assert!(!inspect(&settings).installed.contains_key(file));

        let other = b"upstream build without version info";
        std::fs::write(root.join(file), other).unwrap();
        record(&root, file, other, "2.3", "release-123").unwrap();
        assert_eq!(compare(&root, file, other, "release-123", "2.3"), Some(true));
        assert_eq!(compare(&root, file, other, "replacement", "2.3"), Some(false));
        assert_eq!(compare(&root, file, b"edited", "release-123", "2.3"), None);
        assert_eq!(inspect(&settings).installed[file].as_deref(), Some("2.3"));

        std::fs::write(root.join(file), b"manual replacement").unwrap();
        assert_eq!(inspect(&settings).installed[file], None);
        std::fs::remove_dir_all(root).unwrap();
    }
}
