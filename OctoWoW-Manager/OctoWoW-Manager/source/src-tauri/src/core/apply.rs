//! Prepare client changes in an isolated folder, then commit the changed paths together.

use super::patcher::{self, Tweaks};
use super::platform::{self, DepPolicy, VulkanStatus};
use super::util::{copy_dir, read_from_targz};
use super::{
    plugins,
    transaction::{self, Stage},
    util::{Downloads, Progress},
};
use crate::config::{GpuType, Settings};
use sha1::{Digest, Sha1};
use std::collections::HashSet;
use std::path::{Path, PathBuf};

pub struct ApplyInput<'a> {
    pub wow_dir: &'a Path,
    /// Bundled payload (plugin DLLs, companion addons, AutoLogin GlueXML, dxvk.conf).
    pub payload: &'a Path,
    /// App data folder for downloaded DXVK builds.
    pub cache: &'a Path,
    /// App icon for the shortcut.
    pub icon: Option<PathBuf>,
    pub settings: &'a Settings,
    pub vulkan: VulkanStatus,
    pub progress: Progress<'a>,
}

pub type Log<'a> = &'a (dyn Fn(&'static str, String) + Sync);

/// Safe maxima; above these needs "Unlock limits" (same as v2.6).
pub fn check_limits(s: &Settings) -> Result<(), String> {
    let t = &s.tweaks;
    if s.safety_override {
        return Ok(());
    }
    if t.farclip > 1500 || t.frill > 300 || t.nameplate > 41 || t.max_camera > 100 || t.sound_channels > 64 || t.fov > 2.2689 {
        return Err("One of your engine values exceeds the safe limit. Lower it, or turn on \"Unlock limits\".".into());
    }
    Ok(())
}

fn plugin_enabled(s: &Settings, p: &plugins::PluginInfo) -> bool {
    s.plugins
        .get(p.file)
        .copied()
        .or_else(|| {
            // Preserve an existing custom toggle when promoting a DLL to the catalog.
            s.custom_plugins
                .iter()
                .find(|(name, _)| name.eq_ignore_ascii_case(p.file))
                .map(|(_, enabled)| *enabled)
        })
        .unwrap_or_else(|| {
            if p.file == "SuperWoWhook.dll" {
                Path::new(&s.wow_dir).join(p.file).is_file()
            } else {
                p.default_enabled
            }
        })
}

/// Finds a child folder by name, ignoring case (Linux file systems are case-sensitive).
fn child_ci(dir: &Path, name: &str) -> PathBuf {
    std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .find(|p| p.file_name().is_some_and(|n| n.to_string_lossy().eq_ignore_ascii_case(name)))
        .unwrap_or_else(|| dir.join(name))
}

fn addons_dir(wow_dir: &Path) -> PathBuf {
    child_ci(&child_ci(wow_dir, "Interface"), "AddOns")
}

/// A folder the player manages themselves (installed from a repo or a git checkout).
fn user_managed(dir: &Path) -> bool {
    dir.join(".octowow_meta").is_file() || dir.join(".git").exists()
}

fn migrate_nampower_settings(addons: &Path) -> Result<Option<PathBuf>, String> {
    let folder = child_ci(addons, "nampowersettings");
    if !folder.exists() || folder.join(".nampower-dev").is_file() {
        return Ok(None);
    }
    let manual = "Nampower 5 embeds its settings addon. Move your existing NampowerSettings folder outside AddOns to use the embedded copy.";
    if !folder.is_dir() || user_managed(&folder) {
        return Err(manual.into());
    }

    fn files(root: &Path, dir: &Path, out: &mut Vec<(String, PathBuf)>) -> std::io::Result<()> {
        for entry in std::fs::read_dir(dir)? {
            let entry = entry?;
            let kind = entry.file_type()?;
            let path = entry.path();
            if kind.is_dir() {
                files(root, &path, out)?;
            } else if kind.is_file() {
                let name = path
                    .strip_prefix(root)
                    .unwrap()
                    .to_string_lossy()
                    .replace('\\', "/")
                    .to_ascii_lowercase();
                out.push((name, path));
            } else {
                return Err(std::io::Error::other("linked or special addon entry"));
            }
        }
        Ok(())
    }
    // Only move the exact addon installed by previous Manager builds.
    let mut entries = Vec::new();
    if std::fs::symlink_metadata(&folder).is_ok_and(|meta| meta.is_symlink())
        || files(&folder, &folder, &mut entries).is_err()
        || entries.len() != 19
    {
        return Err(manual.into());
    }
    entries.sort_unstable_by(|a, b| a.0.cmp(&b.0));
    let mut fingerprint = Sha1::new();
    for (name, path) in entries {
        fingerprint.update(name.as_bytes());
        fingerprint.update([0]);
        fingerprint.update(Sha1::digest(std::fs::read(path).map_err(|_| manual)?));
    }
    if super::torrent::hex(&fingerprint.finalize()) != "34b0d252dd5982b6ac5e1c39deb8f922ebc2f449" {
        return Err(manual.into());
    }
    Ok(Some(folder))
}

pub async fn apply(input: ApplyInput<'_>, log: Log<'_>, step: &(dyn Fn(u64, &str) + Sync)) -> Result<Vec<String>, String> {
    let ApplyInput {
        wow_dir,
        payload,
        cache,
        settings: s,
        ..
    } = input;
    let mut warnings = Vec::new();
    if !wow_dir.join("WoW.exe").is_file() {
        return Err("WoW.exe wasn't found in your game folder.".into());
    }
    check_limits(s)?;
    if super::platform::is_game_running() {
        return Err("Close all WoW windows before applying changes; the game locks the files Apply rewrites.".into());
    }
    let catalog = plugins::catalog();
    let live = wow_dir;
    let mut stage = Stage::new(live)?;
    let work = stage.dir.clone();
    let wow_dir = &work;
    let addons = addons_dir(live);
    let mut downloads = Downloads::new(cache, false);
    step(1, "Checking game files and conflicts");
    let mut active = Vec::new();
    for p in &catalog {
        if plugin_enabled(s, p) {
            active.push(p.file.to_lowercase());
        }
    }
    for (file, on) in &s.custom_plugins {
        if file.contains(['/', '\\', ':', '\n', '\r']) || !file.to_lowercase().ends_with(".dll") {
            return Err(format!("Invalid DLL name: {file}"));
        }
        if *on && !plugins::is_replaced_plugin(file) && !plugins::is_catalog_plugin(file) {
            active.push(file.to_lowercase());
        }
    }
    let load_list = live.join("dlls.txt");
    if load_list.exists() {
        for line in std::fs::read_to_string(&load_list).map_err(|e| e.to_string())?.lines() {
            let file = line
                .trim_start_matches('\u{feff}')
                .trim()
                .rsplit(['/', '\\'])
                .next()
                .unwrap_or("")
                .to_lowercase();
            if !plugins::is_catalog_plugin(&file)
                && !plugins::is_replaced_plugin(&file)
                && !s.custom_plugins.keys().any(|k| k.eq_ignore_ascii_case(&file))
            {
                active.push(file);
            }
        }
    }
    for (a, b) in [
        ("ducielperf.dll", "wowturbo.dll"),
        ("no1600x1200.dll", "vanillamultimonitorfix.dll"),
    ] {
        if [a, b].iter().all(|name| active.iter().any(|v| v == name)) {
            return Err(format!("Conflict: disable {a} or {b} before applying."));
        }
    }
    let io = |e: std::io::Error| e.to_string();
    std::fs::copy(live.join("WoW.exe"), work.join("WoW.exe")).map_err(io)?;
    stage.track("WoW_Tweaked.exe", false)?;
    let extra: &[(usize, u8)] = if s.tweaks.corrupt_interface_bypass {
        &CORRUPT_BYPASS
    } else {
        &[]
    };
    let mut tweaks = Tweaks::from_settings(s);
    if active.iter().any(|f| f == "superwowhook.dll") {
        tweaks.quickloot = false;
        tweaks.sound_in_background = false;
    }
    patcher::build_tweaked(&work, &tweaks, extra, s.tweaks.disable_dep)?;

    step(2, "Preparing base files");
    for name in ["VanillaFixes.exe", "VfPatcher.dll", "dxvk.conf"] {
        if name == "dxvk.conf" && !s.reset_dxvk && (live.join(name).exists() || s.gpu_type == GpuType::Off) {
            continue;
        }
        stage.track(name, false)?;
        std::fs::copy(payload.join(name), work.join(name)).map_err(io)?;
    }
    for name in ["AutoLogin.lua", "AutoLogin.xml", "GlueXML.toc"] {
        let rel = format!("Data/Interface/GlueXML/{name}");
        if live.join(&rel).exists() && transaction::digest(&live.join(&rel))? != transaction::digest(&payload.join(&rel))? {
            warnings.push(format!("Kept customized {name}"));
            continue;
        }
        stage.track(&rel, false)?;
        if s.install_autologin {
            std::fs::copy(payload.join(&rel), work.join(&rel)).map_err(io)?;
        }
    }
    step(3, "Preparing DXVK");
    let (dxvk, why) = effective_dxvk(s.gpu_type, &input.vulkan);
    if let Some(w) = why {
        warnings.push(w);
    }
    stage.track("d3d9.dll", true)?;
    stage.track("d3d9.dll.off", true)?;
    if dxvk == GpuType::Off {
        park_d3d9(&work)?;
    } else {
        let (bytes, label) = dxvk_d3d9(payload, cache, dxvk, input.progress).await?;
        std::fs::write(work.join("d3d9.dll"), bytes).map_err(io)?;
        if work.join("d3d9.dll.off").is_file()
            && transaction::digest(&work.join("d3d9.dll.off"))? == transaction::digest(&work.join("d3d9.dll"))?
        {
            std::fs::remove_file(work.join("d3d9.dll.off")).map_err(io)?;
        }
        log("info", label);
    }

    step(4, "Preparing client mods");
    let mut lines = if dxvk == GpuType::Off {
        Vec::new()
    } else {
        vec!["dxvk".into()]
    };
    let mut migrate = None;
    for p in &catalog {
        let enabled = plugin_enabled(s, p);
        if let Some(name) = p.companion_addon {
            let dest = child_ci(&addons, name);
            let rel = dest
                .strip_prefix(live)
                .map_err(|e| e.to_string())?
                .to_string_lossy()
                .replace('\\', "/");
            let marker = format!(".octowow-mods/companions/{}.txt", p.file);
            let owned = std::fs::read_to_string(live.join(&marker))
                .ok()
                .is_some_and(|old| !user_managed(&dest) && transaction::digest(&dest).ok().flatten() == Some(old));
            if dest.exists() && !owned {
                warnings.push(format!("Kept external or customized {name}"));
            } else {
                stage.track(&rel, false)?;
                stage.track(&marker, false)?;
                if enabled {
                    let src = child_ci(&addons_dir(payload), name);
                    copy_dir(&src, &work.join(&rel)).map_err(io)?;
                    std::fs::write(
                        work.join(&marker),
                        transaction::digest(&work.join(&rel))?.ok_or("Missing companion")?,
                    )
                    .map_err(io)?;
                }
            }
        }
        let requested = s.update_plugins.iter().any(|name| name == p.file);
        if !enabled && !requested {
            if p.file == "SuperWoWhook.dll" && live.join(p.file).is_file() {
                stage.track(p.file, false)?;
                stage.track("SuperWoWhook.dll.off", false)?;
                if live.join("SuperWoWhook.dll.off").exists() {
                    return Err("A parked SuperWoW copy already exists".into());
                }
                std::fs::copy(live.join(p.file), work.join("SuperWoWhook.dll.off")).map_err(io)?;
            }
            continue;
        }
        if enabled {
            lines.push(p.file.to_string());
        }
        if !requested && live.join(p.file).is_file() {
            continue;
        }
        stage.track(p.file, false)?;
        if p.file == "SuperWoWhook.dll" && live.join("SuperWoWhook.dll.off").is_file() {
            stage.track("SuperWoWhook.dll.off", false)?;
            if !requested {
                std::fs::copy(live.join("SuperWoWhook.dll.off"), work.join(p.file)).map_err(io)?;
                continue;
            }
        }
        if !enabled && p.file == "SuperWoWhook.dll" {
            return Err("Enable SuperWoW before updating it.".into());
        }
        step(4, &format!("Checking {}", p.file));
        let repo = p.source.ok_or("Missing DLL source")?;
        let asset = plugins::resolve(&mut downloads, repo, p.file)
            .await
            .map_err(|e| format!("{}: {e}", p.file))?;
        let bytes = plugins::download(&mut downloads, &asset, p.file, input.progress)
            .await
            .map_err(|e| format!("{}: {e}", p.file))?;
        std::fs::write(work.join(p.file), &bytes).map_err(io)?;
        stage.track(&format!(".octowow-mods/dll-versions/{}.json", p.file), false)?;
        super::plugin_versions::record(&work, p.file, &bytes, &asset.tag, &asset.revision).map_err(io)?;
        log("info", format!("Prepared {} {}", p.file, asset.tag));
        if p.file == "nampower.dll"
            && asset
                .tag
                .trim_start_matches('v')
                .split('.')
                .next()
                .and_then(|v| v.parse::<u32>().ok())
                .is_some_and(|n| n >= 5)
        {
            match migrate_nampower_settings(&addons) {
                Ok(path) => migrate = path,
                Err(w) => warnings.push(w),
            }
        }
    }
    for (file, on) in &s.custom_plugins {
        if *on && !plugins::is_catalog_plugin(file) && !plugins::is_replaced_plugin(file) && live.join(file).is_file() {
            lines.push(file.clone());
        }
    }
    stage.track("dlls.txt", true)?;
    write_dlls_txt(wow_dir, lines, &catalog, s)?;
    step(5, "Preparing client configuration");
    if s.tweaks.unlimited_script_memory {
        stage.track("WTF/Config.wtf", true)?;
    }
    if s.tweaks.clear_wdb || live.join(".octowow-wdb-blocker").exists() {
        stage.track("WDB", true)?;
        stage.track(".octowow-wdb-blocker", true)?;
        if s.tweaks.clear_wdb && live.join("WDB").is_file() && !live.join(".octowow-wdb-blocker").exists() {
            return Err("An unmanaged WDB file exists. Move it before enabling automatic clearing.".into());
        }
    }
    super::environment::configure(&work, &s.tweaks)?;
    if cfg!(windows) {
        for name in ["PurpleWowLogo.ico", "Play Modernized WoW.lnk"] {
            stage.track(name, true)?;
        }
        if let Err(e) = create_shortcut(&work, live, input.icon.as_deref()) {
            warnings.push(format!("Couldn't create the shortcut: {e}"));
        }
    }
    if let Some(folder) = migrate {
        let rel = folder
            .strip_prefix(live)
            .map_err(|e| e.to_string())?
            .to_string_lossy()
            .replace('\\', "/");
        let legacy = ".octowow-mods/legacy/NampowerSettings";
        if live.join(legacy).exists() {
            warnings.push("A NampowerSettings backup already exists. The addon was left in place.".into());
        } else {
            stage.track(&rel, false)?;
            stage.track(legacy, false)?;
            copy_dir(&folder, &work.join(legacy)).map_err(io)?;
            log("info", format!("Prepared NampowerSettings backup at {legacy}"));
        }
    }
    stage.track(transaction::APPLIED, false)?;
    let mut applied = s.clone();
    applied.launch_command.clear();
    applied.game_mods_meta.clear();
    applied.pending_apply = false;
    applied.reset_dxvk = false;
    applied.update_plugins.clear();
    applied.save(&work.join(transaction::APPLIED)).map_err(io)?;
    step(6, "Installing prepared files");
    stage.commit()?;

    step(6, "Finishing up");
    if s.tweaks.disable_dep {
        if let Some(w) = dep_advice(platform::dep_policy()) {
            log("warn", w.clone());
            warnings.push(w);
        }
    }
    Ok(warnings)
}

// ---------- dlls.txt ----------

/// Rewrites dlls.txt: `dxvk`, our enabled plugins, then every line we don't manage
/// (kept in order), de-duplicated case-insensitively.
fn write_dlls_txt(wow_dir: &Path, ours: Vec<String>, catalog: &[plugins::PluginInfo], s: &Settings) -> Result<(), String> {
    let path = wow_dir.join("dlls.txt");
    let mut managed: HashSet<String> = catalog.iter().map(|p| p.file.to_ascii_lowercase()).collect();
    managed.extend(s.custom_plugins.keys().map(|k| k.to_ascii_lowercase()));
    managed.insert("dxvk".into());

    let existing = if path.exists() {
        std::fs::read_to_string(&path).map_err(|e| format!("Cannot read dlls.txt: {e}"))?
    } else {
        String::new()
    };
    let unmanaged = existing
        .trim_start_matches('\u{feff}')
        .lines()
        .map(str::trim)
        .filter(|l| {
            !l.is_empty()
                && !managed.contains(&l.to_ascii_lowercase())
                && !l
                    .rsplit(['/', '\\'])
                    .next()
                    .is_some_and(|file| plugins::is_replaced_plugin(file) || managed.contains(&file.to_ascii_lowercase()))
        })
        .map(str::to_string);

    let mut seen = HashSet::new();
    let out: Vec<String> = ours
        .into_iter()
        .chain(unmanaged)
        .filter(|l| seen.insert(l.to_ascii_lowercase()))
        .collect();
    std::fs::write(&path, out.join("\n")).map_err(|e| format!("Couldn't write dlls.txt: {e}"))
}

// ---------- DXVK ----------

// Standard (2.6.1) and AMD (2.5.3) ship in the payload; these versions are the
// download fallback when a payload copy is missing.
const DXVK_STANDARD: &str = "2.6.1";
const DXVK_AMD: &str = "2.5.3";
const DXVK_LEGACY: &str = "1.10.3";

/// Steps the chosen DXVK mode down to one this machine can run. DXVK 2.x needs
/// Vulkan 1.3, 1.10.x needs 1.1; without Vulkan the game must use DirectX 9.
/// Returns the mode to install and, if it changed, why.
pub fn effective_dxvk(chosen: GpuType, vk: &VulkanStatus) -> (GpuType, Option<String>) {
    if !vk.checked || chosen == GpuType::Off {
        return (chosen, None);
    }
    let Some(d) = &vk.device else {
        return (GpuType::Off, Some("No Vulkan-capable graphics driver was found, so DXVK was turned off and the game will use DirectX 9. Update your graphics driver to use DXVK.".into()));
    };
    let v = (d.major, d.minor);
    if v < (1, 1) {
        return (
            GpuType::Off,
            Some(format!(
                "{} only supports Vulkan {}.{}, which is too old for DXVK; the game will use DirectX 9.",
                d.name, d.major, d.minor
            )),
        );
    }
    if v < (1, 3) && matches!(chosen, GpuType::Standard | GpuType::Amd) {
        return (GpuType::Legacy, Some(format!("{} supports Vulkan {}.{}; DXVK 2.x needs 1.3, so the older-GPU build (DXVK {DXVK_LEGACY}) was installed instead.", d.name, d.major, d.minor)));
    }
    (chosen, None)
}

/// Moves d3d9.dll aside as d3d9.dll.off (the same name the OctoLauncher uses).
/// Returns whether anything was parked.
fn park_d3d9(wow_dir: &Path) -> Result<bool, String> {
    let (live, off) = (wow_dir.join("d3d9.dll"), wow_dir.join("d3d9.dll.off"));
    if !live.is_file() {
        return Ok(false);
    }
    if off.exists() {
        return Err("Both d3d9.dll and d3d9.dll.off exist. Move the parked file before disabling DXVK.".into());
    }
    std::fs::rename(&live, &off).map_err(|e| format!("Couldn't turn DXVK off (is the game running?): {e}"))?;
    Ok(true)
}

/// d3d9.dll for the chosen mode: the bundled payload copy (v2.6 layout) first,
/// else the official DXVK release (downloaded once and cached).
async fn dxvk_d3d9(payload: &Path, cache: &Path, mode: GpuType, progress: Progress<'_>) -> Result<(Vec<u8>, String), String> {
    let (folder, version) = match mode {
        GpuType::Standard => ("DXVK_Standard", DXVK_STANDARD),
        GpuType::Amd => ("DXVK_AMD", DXVK_AMD),
        GpuType::Legacy => ("DXVK_Legacy", DXVK_LEGACY),
        GpuType::Off => return Err("DXVK is off".into()),
    };
    if let Ok(b) = std::fs::read(payload.join(folder).join("d3d9.dll")) {
        return Ok((b, format!("DXVK {version} (bundled)")));
    }
    let cached = cache.join("dxvk").join(version).join("d3d9.dll");
    if let Ok(b) = std::fs::read(&cached) {
        return Ok((b, format!("DXVK {version}")));
    }
    let url = format!("https://github.com/doitsujin/dxvk/releases/download/v{version}/dxvk-{version}.tar.gz");
    let archive = super::util::transfer(&url, "DXVK", progress).await?;
    let dll = read_from_targz(&archive, &format!("dxvk-{version}/x32/d3d9.dll"))?;
    if let Some(dir) = cached.parent() {
        let _ = std::fs::create_dir_all(dir);
        let _ = std::fs::write(&cached, &dll);
    }
    Ok((dll, format!("DXVK {version}")))
}

// ---------- WoW_Tweaked.exe ----------

/// GlueXML signature-check bypass (v2.6 offsets).
const CORRUPT_BYPASS: [(usize, u8); 6] = [
    (0x2f113a, 0xeb),
    (0x2f113b, 0x19),
    (0x2f1158, 0x03),
    (0x2f11a7, 0x03),
    (0x2f11f0, 0xeb),
    (0x2f11f1, 0xb2),
];

/// WoW_Tweaked.exe is built without the NX-compat flag, so under Windows' default
/// policies DEP is already off for it, with no admin prompt or PowerShell
/// (v2.6 ran an elevated Set-ProcessMitigation). Only forced policies need the player.
fn dep_advice(policy: DepPolicy) -> Option<String> {
    match policy {
        DepPolicy::OptOut => Some(
            "Windows applies DEP to every program unless excluded. To exclude the game: System Properties → Advanced → Performance Settings → Data Execution Prevention → Add WoW_Tweaked.exe.".into(),
        ),
        DepPolicy::AlwaysOn => Some("Windows is set to force DEP on for every program, so it can't be disabled for WoW_Tweaked.exe.".into()),
        DepPolicy::OptIn | DepPolicy::AlwaysOff | DepPolicy::NotApplicable => None,
    }
}

/// "Play Modernized WoW.lnk" in the game folder → VanillaFixes.exe WoW_Tweaked.exe,
/// written directly as a .lnk file (no scripting host).
#[cfg(windows)]
fn create_shortcut(wow_dir: &Path, live: &Path, icon: Option<&Path>) -> Result<(), String> {
    let vf = live.join("VanillaFixes.exe");
    let (target, args) = if wow_dir.join("VanillaFixes.exe").is_file() {
        (vf, Some("WoW_Tweaked.exe".to_string()))
    } else {
        (live.join("WoW_Tweaked.exe"), None)
    };
    let mut link =
        mslnk::ShellLink::new(wow_dir.join(target.file_name().ok_or("Missing shortcut target")?)).map_err(|e| e.to_string())?;
    let id = link.linktarget_mut().ok_or("Missing shortcut target list")?;
    *id = Default::default();
    id.set_linktarget(&target);
    link.set_arguments(args);
    link.set_working_dir(Some(live.to_string_lossy().into_owned()));
    link.set_name(Some("Launch Vanilla WoW with VanillaFixes and Tweaks".into()));
    if let Some(src) = icon.filter(|p| p.is_file()) {
        let dest = wow_dir.join("PurpleWowLogo.ico");
        if std::fs::copy(src, &dest).is_ok() {
            link.set_icon_location(Some(live.join("PurpleWowLogo.ico").to_string_lossy().into_owned()));
        }
    }
    link.create_lnk(wow_dir.join("Play Modernized WoW.lnk"))
        .map_err(|e| e.to_string())
}

#[cfg(not(windows))]
fn create_shortcut(_: &Path, _: &Path, _: Option<&Path>) -> Result<(), String> {
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::super::util::remove_dir_force;
    use super::*;

    #[tokio::test]
    async fn offline_apply_preserves_customizations_and_restores_only_unchanged_files() {
        let root = super::super::util::scratch_dir(&std::env::temp_dir(), "apply-test").unwrap();
        let payload = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("payload");
        let mut exe = vec![0; 0x470000];
        exe[..2].copy_from_slice(b"MZ");
        std::fs::write(root.join("WoW.exe"), exe).unwrap();
        std::fs::write(root.join("ClassicAPI.dll"), b"existing").unwrap();
        std::fs::write(root.join("dxvk.conf"), b"custom settings").unwrap();
        let external = root.join("Interface/AddOns/SuperAPI");
        std::fs::create_dir_all(&external).unwrap();
        std::fs::write(external.join("custom.txt"), b"external").unwrap();
        let mut settings = Settings {
            wow_dir: root.to_string_lossy().into(),
            gpu_type: GpuType::Off,
            ..Settings::default()
        };
        settings.tweaks.disable_dep = false;
        for p in plugins::catalog() {
            settings.plugins.insert(p.file.into(), p.file == "ClassicAPI.dll");
        }
        let run = |s: Settings| {
            let (root, payload) = (root.clone(), payload.clone());
            async move {
                apply(
                    ApplyInput {
                        wow_dir: &root,
                        payload: &payload,
                        cache: &root,
                        settings: &s,
                        icon: None,
                        vulkan: VulkanStatus::default(),
                        progress: &|_, _, _| {},
                    },
                    &|_, _| {},
                    &|_, _| {},
                )
                .await
            }
        };
        run(settings.clone()).await.unwrap();
        assert_eq!(std::fs::read(root.join("dxvk.conf")).unwrap(), b"custom settings");
        assert_eq!(std::fs::read(root.join("ClassicAPI.dll")).unwrap(), b"existing");
        #[cfg(windows)]
        assert!(root.join("Play Modernized WoW.lnk").is_file());
        assert_eq!(std::fs::read(external.join("custom.txt")).unwrap(), b"external");
        assert!(transaction::has_backup(&root));
        settings.plugins.insert("perf_boost.dll".into(), true);
        std::fs::write(root.join("perf_boost.dll"), b"existing").unwrap();
        settings.reset_dxvk = true;
        settings.tweaks.farclip = 900;
        run(settings.clone()).await.unwrap();
        assert!(root.join("Interface/AddOns/perfboostsettings").is_dir());
        let default = std::fs::read(payload.join("dxvk.conf")).unwrap();
        assert_eq!(std::fs::read(root.join("dxvk.conf")).unwrap(), default);
        std::fs::write(root.join("dxvk.conf"), b"newer edit").unwrap();
        assert!(transaction::restore(&root).is_err());
        assert_eq!(std::fs::read(root.join("dxvk.conf")).unwrap(), b"newer edit");
        std::fs::write(root.join("dxvk.conf"), default).unwrap();
        let previous = transaction::restore(&root).unwrap().unwrap();
        assert_eq!(previous.tweaks.farclip, 1500);
        assert_eq!(std::fs::read(root.join("dxvk.conf")).unwrap(), b"custom settings");
        assert!(!transaction::has_backup(&root));
        assert!(!root.join("Interface/AddOns/perfboostsettings").exists());
        settings.reset_dxvk = false;
        run(settings.clone()).await.unwrap();
        let personal = root.join("Interface/AddOns/perfboostsettings/MyEdits.txt");
        std::fs::write(&personal, b"my edits").unwrap();
        settings.plugins.insert("perf_boost.dll".into(), false);
        run(settings.clone()).await.unwrap();
        assert_eq!(std::fs::read(personal).unwrap(), b"my edits");
        settings.reset_dxvk = true;
        settings.tweaks.clear_wdb = true;
        std::fs::write(root.join("WDB"), b"foreign").unwrap();
        assert!(run(settings.clone()).await.is_err());
        assert_eq!(std::fs::read(root.join("dxvk.conf")).unwrap(), b"custom settings");
        settings.plugins.insert("ducielperf.dll".into(), true);
        settings.custom_plugins.insert("WoWTurbo.dll".into(), true);
        assert!(run(settings).await.unwrap_err().contains("Conflict"));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn dlls_txt_keeps_unmanaged_and_dedupes() {
        let dir = std::env::temp_dir().join(format!("octo-dlls-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("dlls.txt"), "\u{feff}dxvk\nnampower.dll\nMyHook.dll\n\nbigcursor.dll\nmyhook.dll\nold-custom.dll\ndll\\Interact.dll\nTransmogFix.dll\nWorldMarkers.dll\nweirdperformance.dll\ndll/ducielperf.dll\nmods/OctoLogin.dll\n").unwrap();
        let mut s = Settings::default();
        s.custom_plugins.insert("old-custom.dll".into(), false);
        let ours = vec![
            "dxvk".into(),
            "ClassicAPI.dll".into(),
            "nampower.dll".into(),
            "ducielperf.dll".into(),
        ];
        write_dlls_txt(&dir, ours, &plugins::catalog(), &s).unwrap();
        let got = std::fs::read_to_string(dir.join("dlls.txt")).unwrap();
        assert_eq!(got, "dxvk\nClassicAPI.dll\nnampower.dll\nducielperf.dll\nMyHook.dll");
        std::fs::remove_dir_all(&dir).ok();
    }

    /// Full Apply against a scratch client built from the live release:
    ///   cargo test live_apply -- --ignored --nocapture
    #[tokio::test]
    #[ignore]
    async fn live_apply_end_to_end() {
        use crate::core::torrent::Torrent;
        use crate::core::updater::{analyze, download, AnalyzeInput, DownloadInput, Updater};
        use std::sync::atomic::AtomicBool;

        let base = std::env::temp_dir().join(format!("octo-e2e-{}", std::process::id()));
        let _ = remove_dir_force(&base);
        let wow = base.join("client");
        let up = Updater::new(base.join("appdata"));

        // 1. A minimal real client: WoW.exe + runtime files from the release.
        let (bytes, _) = up.fetch_release().await.unwrap();
        let t = Torrent::parse(&bytes).unwrap();
        let mut plan = analyze(
            AnalyzeInput {
                release: &t,
                published: None,
                root: &wow,
                baseline: None,
                deep: false,
            },
            &|_, _| {},
            &|_, _| {},
            &AtomicBool::new(false),
        )
        .unwrap();
        for f in plan.files.iter_mut() {
            f.download = matches!(f.path.as_str(), "WoW.exe" | "fmod.dll" | "realmlist.wtf");
        }
        plan.obsolete.clear();
        download(
            DownloadInput {
                updater: &up,
                release: &t,
                root: &wow,
                plan: &plan,
            },
            &|_, m| println!("[dl] {m}"),
            &|_| {},
        )
        .await
        .unwrap();
        std::fs::create_dir_all(wow.join("Data")).unwrap();
        std::fs::write(wow.join("MyHook.dll"), b"custom").unwrap();
        std::fs::write(
            wow.join("dlls.txt"),
            "SomeoneElses.dll
",
        )
        .unwrap();

        // 2. Apply with v2.6-like defaults, one GitHub "Latest" plugin, one custom DLL.
        let payload = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("payload");
        let mut s = Settings {
            wow_dir: wow.to_string_lossy().into(),
            ..Settings::default()
        };
        s.tweaks.fov = 2.1235;
        s.tweaks.disable_dep = true; // only clears the exe's NX-compat flag
        s.custom_plugins.insert("MyHook.dll".into(), true);
        let run = |s: Settings| {
            let (wow, payload, cache) = (wow.clone(), payload.clone(), base.join("appdata"));
            async move {
                apply(
                    ApplyInput {
                        wow_dir: &wow,
                        payload: &payload,
                        cache: &cache,
                        icon: None,
                        settings: &s,
                        vulkan: VulkanStatus::default(),
                        progress: &|_, _, _| {},
                    },
                    &|l, m| println!("[{l}] {m}"),
                    &|n, m| println!("step {n}: {m}"),
                )
                .await
            }
        };
        let warnings = run(s.clone()).await.unwrap();
        println!("warnings: {warnings:?}");

        let tweaked = std::fs::read(wow.join("WoW_Tweaked.exe")).unwrap();
        assert_eq!(tweaked.len(), std::fs::metadata(wow.join("WoW.exe")).unwrap().len() as usize);
        assert_eq!(tweaked[0x2f113a], 0xeb, "corrupt-interface bypass applied");
        let dlls = std::fs::read_to_string(wow.join("dlls.txt")).unwrap();
        println!(
            "dlls.txt:
{dlls}"
        );
        assert!(dlls.starts_with(
            "dxvk
ClassicAPI.dll
nampower.dll"
        ));
        assert!(dlls.lines().any(|line| line == "ducielperf.dll"));
        assert!(
            dlls.ends_with(
                "MyHook.dll
SomeoneElses.dll"
            ),
            "custom + unmanaged lines kept"
        );
        assert!(wow.join("d3d9.dll").is_file() && wow.join("dxvk.conf").is_file() && wow.join("VanillaFixes.exe").is_file());
        assert!(wow.join("Data/Interface/GlueXML/AutoLogin.lua").is_file());
        assert!(!child_ci(&addons_dir(&wow), "SuperAPI").exists());
        if cfg!(windows) {
            assert!(wow.join("Play Modernized WoW.lnk").is_file());
        }

        // 3. Turn a plugin with a companion addon and autologin off; re-apply.
        s.plugins.insert("SuperWoWhook.dll".into(), false);
        s.install_autologin = false;
        run(s.clone()).await.unwrap();
        assert!(!wow.join("SuperWoWhook.dll").exists());
        assert!(
            !child_ci(&addons_dir(&wow), "SuperAPI").exists(),
            "companion removed and not copied back"
        );
        assert!(!std::fs::read_to_string(wow.join("dlls.txt"))
            .unwrap()
            .contains("SuperWoWhook"));
        assert!(!wow.join("Data/Interface/GlueXML/AutoLogin.lua").exists());

        remove_dir_force(&base).unwrap();
    }

    #[test]
    fn dxvk_steps_down_for_weak_or_missing_vulkan() {
        use crate::core::platform::VulkanDevice;
        let gpu = |major, minor| VulkanStatus {
            checked: true,
            device: Some(VulkanDevice {
                name: "GPU".into(),
                vendor_id: 0x10de,
                major,
                minor,
            }),
        };
        assert_eq!(effective_dxvk(GpuType::Standard, &gpu(1, 3)).0, GpuType::Standard);
        assert_eq!(effective_dxvk(GpuType::Amd, &gpu(1, 2)).0, GpuType::Legacy);
        assert_eq!(effective_dxvk(GpuType::Legacy, &gpu(1, 1)), (GpuType::Legacy, None));
        assert_eq!(effective_dxvk(GpuType::Standard, &gpu(1, 0)).0, GpuType::Off);
        assert_eq!(
            effective_dxvk(
                GpuType::Standard,
                &VulkanStatus {
                    checked: true,
                    device: None
                }
            )
            .0,
            GpuType::Off
        );
        assert_eq!(
            effective_dxvk(GpuType::Standard, &VulkanStatus::default()),
            (GpuType::Standard, None),
            "unchecked (macOS) keeps the choice"
        );
        assert_eq!(effective_dxvk(GpuType::Off, &gpu(1, 3)).0, GpuType::Off);
    }

    #[test]
    fn park_moves_d3d9_aside() {
        let dir = std::env::temp_dir().join(format!("octo-park-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("d3d9.dll"), b"dxvk").unwrap();
        assert!(park_d3d9(&dir).unwrap());
        assert!(!dir.join("d3d9.dll").exists() && dir.join("d3d9.dll.off").is_file());
        assert!(!park_d3d9(&dir).unwrap(), "nothing left to park");
        std::fs::remove_dir_all(&dir).ok();
    }

    /// Writes a shortcut into a fixed temp folder for Windows itself to inspect afterwards.
    #[cfg(windows)]
    #[test]
    #[ignore]
    fn shortcut_for_inspection() {
        let dir = std::env::temp_dir().join("octo-shortcut-check");
        let _ = remove_dir_force(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("VanillaFixes.exe"), b"MZ").unwrap();
        std::fs::write(dir.join("WoW_Tweaked.exe"), b"MZ").unwrap();
        let icon = crate::core::payload::unpack(&std::env::temp_dir().join("octo-shortcut-data"))
            .unwrap()
            .icon;
        create_shortcut(&dir, &dir, Some(&icon)).unwrap();
        println!("{}", dir.join("Play Modernized WoW.lnk").display());
    }

    #[test]
    fn limits() {
        let mut s = Settings::default();
        assert!(check_limits(&s).is_ok());
        s.tweaks.farclip = 5000;
        assert!(check_limits(&s).is_err());
        s.safety_override = true;
        assert!(check_limits(&s).is_ok());
    }
}
