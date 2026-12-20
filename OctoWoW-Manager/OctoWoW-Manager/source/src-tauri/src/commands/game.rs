//! Apply Changes, Play, app update check and v2.6 settings import.

use super::CmdResult;
use crate::config::Settings;
use crate::core::{app_update, apply, launch, migrate, platform, torrent::Torrent};
use crate::jobs;
use crate::state::AppState;
use serde::Serialize;
use sha1::{Digest, Sha1};
use std::path::PathBuf;
use tauri::{AppHandle, Emitter, Manager, State};

/// Run Apply with the settings captured when the job started.
pub(crate) async fn run_apply(app: &AppHandle, settings: &Settings, ctx: &jobs::JobCtx) -> CmdResult<Vec<String>> {
    let wow_dir = PathBuf::from(settings.wow_dir.trim());
    if settings.wow_dir.trim().is_empty() {
        return Err("Set your WoW folder in Game Settings first.".into());
    }
    let cache = app.path().app_data_dir().map_err(|e| e.to_string())?;
    let bundled = crate::core::payload::unpack(&cache)?;
    let vulkan = vulkan_status(app).await;
    apply::apply(
        apply::ApplyInput {
            wow_dir: &wow_dir,
            payload: &bundled.payload,
            cache: &cache,
            icon: Some(bundled.icon),
            settings,
            vulkan,
            progress: &|done, total, file| ctx.transfer(done, total, file),
        },
        &|level, text| {
            let _ = app.emit("client-log", crate::core::updater::LogLine { level, text });
        },
        &|n, label| ctx.progress(n, 6, label),
    )
    .await
}

/// Vulkan capabilities, probed once per run (loading GPU drivers isn't free).
async fn vulkan_status(app: &AppHandle) -> platform::VulkanStatus {
    let st = app.state::<AppState>();
    if let Some(v) = st.vulkan.get() {
        return v.clone();
    }
    let v = tauri::async_runtime::spawn_blocking(platform::vulkan_status)
        .await
        .unwrap_or_default();
    st.vulkan.get_or_init(|| v).clone()
}

/// What DXVK can do on this machine, for the Game Settings hint.
#[tauri::command]
pub async fn gpu_info(app: AppHandle) -> CmdResult<platform::VulkanStatus> {
    Ok(vulkan_status(&app).await)
}

#[tauri::command]
pub fn apply_changes(app: AppHandle, state: State<AppState>) -> CmdResult<u64> {
    let guard = state.writing()?;
    let settings = state.snapshot();
    state.wow_dir()?;
    apply::check_limits(&settings)?;
    Ok(jobs::spawn(&app.clone(), "Applying changes", move |ctx| async move {
        let _guard = guard;
        let warnings = run_apply(&app, &settings, &ctx).await?;
        ctx.changed("applyState");
        if !settings.update_plugins.is_empty() {
            ctx.changed("pluginUpdates");
        }
        ctx.changed("pluginInventory");
        ctx.changed("client");
        Ok(if warnings.is_empty() {
            "Installation and patching complete".to_string()
        } else {
            format!("Done with warnings: {}", warnings.join("; "))
        })
    }))
}

#[tauri::command]
pub fn launch_game(state: State<AppState>) -> CmdResult<()> {
    let _guard = state.reserve()?;
    let settings = state.snapshot();
    let root = state.wow_dir()?;
    crate::core::mod_catalog::check_repair_bot_before_launch(&root)?;
    launch::launch(&root, &settings.launch_command)
}

#[tauri::command]
pub fn apply_state(path: String) -> (Option<Settings>, bool) {
    let root = PathBuf::from(path);
    (
        crate::core::transaction::applied(&root),
        crate::core::transaction::has_backup(&root),
    )
}

#[tauri::command]
pub async fn restore_apply(app: AppHandle, state: State<'_, AppState>) -> CmdResult<Settings> {
    let _guard = state.writing()?;
    let root = state.wow_dir()?;
    let mut current = state.snapshot();
    let restored = super::blocking(move || crate::core::transaction::restore(&root)).await?;
    if let Some(previous) = restored {
        current.plugins = previous.plugins;
        current.custom_plugins = previous.custom_plugins;
        current.tweaks = previous.tweaks;
        current.gpu_type = previous.gpu_type;
        current.install_autologin = previous.install_autologin;
        current.safety_override = previous.safety_override;
        current.pending_apply = false;
    } else {
        current.pending_apply = true;
    }
    current.update_plugins.clear();
    current.reset_dxvk = false;
    state.replace(current.clone())?;
    for key in ["applyState", "pluginInventory", "pluginUpdates", "client"] {
        super::changed(&app, key);
    }
    Ok(current)
}

#[tauri::command]
pub async fn check_app_update() -> CmdResult<app_update::AppUpdate> {
    app_update::check().await
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ImportResult {
    settings: Settings,
    summary: String,
}

/// Reads a v2.6 `octowow_config.json`. If its last client sync matches the
/// current release, that release becomes the updater's baseline.
#[tauri::command]
pub async fn import_legacy_config(state: State<'_, AppState>, path: String) -> CmdResult<ImportResult> {
    let imported = migrate::import_v26(&PathBuf::from(&path), &state.snapshot())?;
    let mut summary = imported.summary;
    if let Some(hash) = imported.client_hash.filter(|_| !imported.settings.wow_dir.is_empty()) {
        if let Ok((bytes, _)) = state.updater.fetch_release().await {
            if crate::core::torrent::hex(&Sha1::digest(&bytes[..])) == hash.to_ascii_lowercase() {
                if let Ok(t) = Torrent::parse(&bytes) {
                    state
                        .updater
                        .save_baseline(&imported.settings.wow_dir, &bytes, &t.info_hash, false)?;
                    summary.push_str(", plus your last client sync");
                }
            }
        }
    }
    Ok(ImportResult {
        settings: imported.settings,
        summary,
    })
}
