//! Client Mods catalog, release checks and custom DLLs. Apply handles installation.

use super::util::{Downloads, Progress};
use serde::{Deserialize, Serialize};
use std::io::Read;
use std::path::Path;

#[derive(Clone, Copy, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum PluginGroup {
    Core,
    Optional,
}

#[derive(Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PluginInfo {
    pub file: &'static str,
    pub group: PluginGroup,
    pub description: &'static str,
    pub default_enabled: bool,
    /// GitHub, git.duciel.dev, or Codeberg repository, or direct HTTPS DLL URL.
    pub source: Option<&'static str>,
    /// Addon folder that ships alongside the DLL.
    pub companion_addon: Option<&'static str>,
}

const WEIRDUTILS_VERSION: &str = "v0.7.0";

pub fn catalog() -> Vec<PluginInfo> {
    static CATALOG: std::sync::OnceLock<Vec<PluginInfo>> = std::sync::OnceLock::new();
    CATALOG
        .get_or_init(|| serde_json::from_str(include_str!("../../../src/lib/plugins.json")).expect("embedded plugin catalog"))
        .clone()
}

pub fn is_replaced_plugin(file: &str) -> bool {
    ["weirdperformance.dll", "transmogfix.dll", "worldmarkers.dll", "interact.dll"]
        .iter()
        .any(|name| file.eq_ignore_ascii_case(name))
}

pub fn is_catalog_plugin(file: &str) -> bool {
    catalog().iter().any(|p| p.file.eq_ignore_ascii_case(file))
}

async fn release_for(cache: &mut Downloads, repo: &str) -> Result<serde_json::Value, String> {
    let url = if let Some(repo) = repo.strip_prefix("codeberg:") {
        format!("https://codeberg.org/api/v1/repos/{repo}/releases/tags/{WEIRDUTILS_VERSION}")
    } else if let Some(repo) = repo.strip_prefix("ducielgit:") {
        format!("https://git.duciel.dev/api/v1/repos/{repo}/releases/latest")
    } else {
        format!("https://api.github.com/repos/{repo}/releases/latest")
    };
    let data = cache.get(&url, "", "", &|_, _, _| {}).await?;
    serde_json::from_slice(&data).map_err(|_| "Invalid release response".into())
}

const RETROCRO_VERSION: &str = "Version from RetroCro";

fn release_version(release: &serde_json::Value, file: &str) -> Option<String> {
    if file.eq_ignore_ascii_case("SuperWoWhook.dll") {
        if let Some(version) = release["name"].as_str().and_then(|name| name.strip_prefix("SuperWoW ")) {
            return Some(version.trim().to_string());
        }
    }
    release["tag_name"].as_str().map(str::to_string)
}

pub struct Asset {
    pub tag: String,
    url: String,
    pub revision: String,
    zipped: bool,
}

async fn retrocro_revision(cache: &mut Downloads, file: &str) -> Result<String, String> {
    let data = cache
        .get(
            "https://api.github.com/repos/RetroCro/TurtleWoW-Mods/git/trees/main?recursive=1",
            "",
            "",
            &|_, _, _| {},
        )
        .await?;
    let tree: serde_json::Value = serde_json::from_slice(&data).map_err(|_| "Invalid RetroCro file list")?;
    let path = format!("Archive/DLL BACKUP/{file}");
    let hash = tree["tree"]
        .as_array()
        .and_then(|files| files.iter().find(|v| v["path"] == path))
        .and_then(|v| v["sha"].as_str())
        .ok_or("Missing RetroCro file metadata")?;
    Ok(format!("blob:{hash}"))
}

pub async fn resolve(cache: &mut Downloads, repo: &str, file: &str) -> Result<Asset, String> {
    if repo.starts_with("https://") {
        return Ok(Asset {
            tag: RETROCRO_VERSION.into(),
            url: repo.into(),
            revision: retrocro_revision(cache, file).await?,
            zipped: false,
        });
    }
    let release = release_for(cache, repo).await?;
    let tag = release_version(&release, file)
        .filter(|t| !t.is_empty())
        .ok_or("Missing release tag")?;
    let assets = release["assets"].as_array().ok_or("Missing release assets")?;
    let named = |a: &&serde_json::Value| a["name"].as_str().is_some_and(|n| n.eq_ignore_ascii_case(file));
    let asset = assets
        .iter()
        .find(named)
        .or_else(|| {
            assets
                .iter()
                .find(|a| a["name"].as_str().is_some_and(|n| n.to_ascii_lowercase().ends_with(".zip")))
        })
        .ok_or_else(|| format!("The {tag} release has no {file}"))?;
    let url = asset["browser_download_url"]
        .as_str()
        .filter(|u| u.starts_with("https://"))
        .ok_or("Missing HTTPS asset link")?
        .to_string();
    let revision = format!(
        "{url}:{tag}:{}:{}:{}:{}",
        asset["id"], asset["updated_at"], asset["size"], asset["digest"]
    );
    Ok(Asset {
        tag,
        url,
        revision,
        zipped: !named(&asset),
    })
}

pub async fn download(cache: &mut Downloads, asset: &Asset, file: &str, progress: Progress<'_>) -> Result<Vec<u8>, String> {
    let bytes = cache.get(&asset.url, &asset.revision, file, progress).await?;
    let tag = &asset.tag;
    let lower = file.to_ascii_lowercase();
    if asset.revision.starts_with("blob:") && super::plugin_versions::matches_blob(&bytes, &asset.revision) != Some(true) {
        return Err("RetroCro download differs from the checked revision. Refresh DLL updates.".into());
    }
    if !asset.zipped {
        validate_dll(&bytes)?;
        return Ok(bytes);
    }
    {
        let mut zip = zip::ZipArchive::new(std::io::Cursor::new(bytes)).map_err(|e| e.to_string())?;
        for i in 0..zip.len() {
            let mut entry = zip.by_index(i).map_err(|e| e.to_string())?;
            let name = entry
                .name()
                .map_err(|e| e.to_string())?
                .rsplit(['/', '\\'])
                .next()
                .unwrap_or("")
                .to_ascii_lowercase();
            if name == lower {
                let mut out = Vec::new();
                entry.read_to_end(&mut out).map_err(|e| e.to_string())?;
                validate_dll(&out)?;
                return Ok(out);
            }
        }
        Err(format!("{file} not found in the {tag} release zip"))
    }
}

pub async fn check(root: &Path, cache: &Path, refresh: bool) -> super::plugin_versions::UpstreamCheck {
    let mut out = super::plugin_versions::UpstreamCheck::default();
    let mut groups = std::collections::BTreeMap::<_, Vec<_>>::new();
    for p in catalog() {
        if let Some(repo) = p.source {
            let group = if repo.starts_with("https://") { "RetroCro" } else { repo };
            groups.entry(group).or_default().push((repo, p.file));
        }
    }
    let mut jobs = tokio::task::JoinSet::new();
    for files in groups.into_values() {
        let root = root.to_owned();
        let mut downloads = Downloads::new(cache, refresh);
        jobs.spawn(async move {
            let mut results = super::plugin_versions::UpstreamCheck::default();
            for (repo, file) in files {
                let result = async {
                    let asset = resolve(&mut downloads, repo, file).await?;
                    results.latest.insert(file.into(), asset.tag.clone());
                    if let Ok(local) = std::fs::read(root.join(file)) {
                        match super::plugin_versions::compare(&root, file, &local, &asset.revision, &asset.tag) {
                            Some(true) => {
                                results.installed.insert(file.into(), asset.tag);
                            }
                            Some(false) => {
                                results.updates.insert(file.into(), asset.tag);
                            }
                            None => {
                                results.unknown.push(file.to_string());
                            }
                        }
                    }
                    Ok::<(), String>(())
                }
                .await;
                if let Err(error) = result {
                    results.updates.insert(file.into(), format!("!{error}"));
                }
            }
            results
        });
    }
    while let Some(job) = jobs.join_next().await {
        if let Ok(result) = job {
            out.unknown.extend(result.unknown);
            out.latest.extend(result.latest);
            out.installed.extend(result.installed);
            out.updates.extend(result.updates);
        }
    }
    out
}

/// Copies a custom DLL into the game folder. Returns its file name.
pub fn add_custom(wow_dir: &Path, src: &Path) -> Result<String, String> {
    let name = src
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .ok_or("Not a file")?;
    if !name.to_ascii_lowercase().ends_with(".dll") {
        return Err(format!("{name} is not a .dll"));
    }
    if is_replaced_plugin(&name) {
        return Err(format!("{name} is replaced by DucielPerf."));
    }
    if is_catalog_plugin(&name) {
        return Err(format!("{name} is already managed by the manager; toggle it above instead."));
    }
    if name.eq_ignore_ascii_case("d3d9.dll") {
        return Err("d3d9.dll is managed by the DXVK setting.".into());
    }
    let dest = wow_dir.join(&name);
    let same = std::fs::canonicalize(src)
        .ok()
        .zip(std::fs::canonicalize(&dest).ok())
        .is_some_and(|(a, b)| a == b);
    if !same && dest.exists() {
        return Err(format!(
            "A file named {name} already exists. Select it from the game folder or move it first."
        ));
    }
    if !same {
        std::fs::copy(src, &dest).map_err(|e| format!("Couldn't copy {name} into your game folder: {e}"))?;
    }
    Ok(name)
}

pub fn remove_custom(wow_dir: &Path, file: &str) -> Result<(), String> {
    if file.contains(['/', '\\', ':'])
        || is_catalog_plugin(file)
        || !file.to_lowercase().ends_with(".dll")
        || file.eq_ignore_ascii_case("d3d9.dll")
    {
        return Err(format!("Refusing to delete {file}"));
    }
    match std::fs::remove_file(wow_dir.join(file)) {
        Ok(()) => Ok(()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(format!("Couldn't delete {file} (is the game running?): {e}")),
    }
}

/// Detect the hook independently of staged plugin settings.
pub fn has_superwow(dir: &Path) -> bool {
    std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .any(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case("SuperWoWhook.dll") && e.path().is_file())
}

fn validate_dll(bytes: &[u8]) -> Result<(), String> {
    if bytes.len() < 0x40 || bytes.get(..2) != Some(&b"MZ"[..]) {
        return Err("Downloaded file is not a Windows DLL".into());
    }
    let pe = u32::from_le_bytes(bytes[0x3c..0x40].try_into().unwrap()) as usize;
    if bytes.get(pe..pe.saturating_add(4)) != Some(&b"PE\0\0"[..]) {
        return Err("Downloaded DLL has no valid PE header".into());
    }
    let header = bytes.get(pe..pe.saturating_add(24)).ok_or("Truncated DLL header")?;
    let flags = u16::from_le_bytes([header[22], header[23]]);
    if header[4..6] != [0x4c, 0x01] || flags & 0x2000 == 0 {
        return Err("Downloaded file is not a 32-bit x86 DLL".into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    #[tokio::test]
    #[ignore]
    async fn live_catalog_sources() {
        let temp = super::super::util::scratch_dir(&std::env::temp_dir(), "catalog-test").unwrap();
        for plugin in super::catalog() {
            std::fs::write(temp.join(plugin.file), b"old").unwrap();
        }
        let report = super::check(&temp, &temp, true).await;
        for (file, status) in &report.updates {
            println!("{file}: {status}");
        }
        std::fs::remove_dir_all(temp).unwrap();
        assert_eq!(report.latest.len(), super::catalog().len());
        assert!(report.updates.values().all(|v| !v.starts_with('!')));
        assert!(report.unknown.iter().any(|file| file == "SuperWoWhook.dll"));
    }

    #[tokio::test]
    #[ignore]
    async fn live_ducielperf_latest() {
        let plugin = super::catalog().into_iter().find(|p| p.file == "ducielperf.dll").unwrap();
        let repo = plugin.source.unwrap();
        let temp = super::super::util::scratch_dir(&std::env::temp_dir(), "duciel").unwrap();
        let mut cache = super::Downloads::new(&temp, true);
        let release = super::resolve(&mut cache, repo, plugin.file).await.unwrap();
        let dll = super::download(&mut cache, &release, plugin.file, &|_, _, _| {})
            .await
            .unwrap();
        println!("{} {}: {} bytes", plugin.file, release.tag, dll.len());
        std::fs::remove_dir_all(temp).unwrap();
    }

    /// "Latest (GitHub)" for UnitXP comes from brues-code's fork and must be a 32-bit DLL.
    #[tokio::test]
    #[ignore]
    async fn live_unitxp_latest() {
        let temp = super::super::util::scratch_dir(&std::env::temp_dir(), "unitxp").unwrap();
        let mut cache = super::Downloads::new(&temp, true);
        let release = super::resolve(&mut cache, "brues-code/UnitXP_SP3", "UnitXP_SP3.dll")
            .await
            .unwrap();
        let dll = super::download(&mut cache, &release, "UnitXP_SP3.dll", &|_, _, _| {})
            .await
            .unwrap();
        let tag = release.tag;
        std::fs::remove_dir_all(temp).unwrap();
        let pe = u32::from_le_bytes(dll[0x3c..0x40].try_into().unwrap()) as usize;
        assert_eq!(&dll[pe + 4..pe + 6], &0x14cu16.to_le_bytes(), "32-bit, like WoW");
        println!("UnitXP_SP3.dll {tag}: {} bytes", dll.len());
    }
}
