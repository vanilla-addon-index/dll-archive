//! Custom Patches (MPQ files) and Client Mods (plugin catalog, custom DLLs).

use super::{blocking, changed, CmdResult};
use crate::core::{mpq, plugins};
use crate::state::AppState;
use std::path::PathBuf;
use tauri::{AppHandle, Manager, State};

#[tauri::command]
pub fn get_plugin_catalog() -> Vec<plugins::PluginInfo> {
    plugins::catalog()
}

#[tauri::command]
pub async fn scan_game_mods(state: State<'_, AppState>) -> CmdResult<Vec<mpq::MpqEntry>> {
    let dir = state.wow_dir()?;
    let meta = state.snapshot().game_mods_meta;
    blocking(move || mpq::scan(&dir, &meta).map_err(|e| format!("Couldn't read the Data folder: {e}"))).await
}

#[tauri::command]
pub fn mpq_set_enabled(app: AppHandle, state: State<AppState>, base_name: String, enabled: bool) -> CmdResult<()> {
    let _guard = state.writing()?;
    mpq::set_enabled(&state.wow_dir()?, &base_name, enabled)?;
    changed(&app, "gameMods");
    Ok(())
}

#[tauri::command]
pub fn mpq_delete(app: AppHandle, state: State<AppState>, file_name: String) -> CmdResult<()> {
    let _guard = state.writing()?;
    mpq::delete(&state.wow_dir()?, &file_name)?;
    changed(&app, "gameMods");
    Ok(())
}

/// Copies an .mpq into Data/. Returns the installed file name.
#[tauri::command]
pub async fn mpq_install(app: AppHandle, state: State<'_, AppState>, path: String) -> CmdResult<String> {
    let _guard = state.writing()?;
    let dir = state.wow_dir()?;
    let name = blocking(move || mpq::install(&dir, &PathBuf::from(path))).await?;
    changed(&app, "gameMods");
    Ok(name)
}

/// Copies a DLL into the game folder. Returns its file name.
#[tauri::command]
pub fn custom_dll_add(state: State<AppState>, path: String) -> CmdResult<String> {
    let _guard = state.writing()?;
    plugins::add_custom(&state.wow_dir()?, &PathBuf::from(path))
}

#[tauri::command]
pub fn custom_dll_remove(state: State<AppState>, file: String) -> CmdResult<()> {
    let _guard = state.writing()?;
    plugins::remove_custom(&state.wow_dir()?, &file)
}

#[tauri::command]
pub fn get_mod_catalog() -> Vec<crate::core::mod_catalog::ModInfo> {
    crate::core::mod_catalog::catalog()
}
#[tauri::command]
pub async fn check_mod_updates(state: State<'_, AppState>, online: bool) -> CmdResult<Vec<crate::core::mod_catalog::ModStatus>> {
    let dir = state.wow_dir()?;
    Ok(crate::core::mod_catalog::check(&dir, online).await)
}
#[tauri::command]
pub fn catalog_mod_install(app: AppHandle, state: State<AppState>, id: String) -> CmdResult<u64> {
    let guard = state.writing()?;
    let dir = state.wow_dir()?;
    Ok(crate::jobs::spawn(
        &app.clone(),
        "Installing game mod",
        move |ctx| async move {
            let _guard = guard;
            if crate::core::platform::is_game_running() {
                return Err("Close WoW before installing mods".into());
            }
            crate::core::mod_catalog::install_with_progress(&dir, &id, &|done, total, file| ctx.transfer(done, total, file))
                .await?;
            ctx.changed("gameMods");
            ctx.changed("modInventory");
            Ok("Mod installed".into())
        },
    ))
}
#[tauri::command]
pub async fn catalog_mod_toggle(app: AppHandle, state: State<'_, AppState>, id: String, enabled: bool) -> CmdResult<()> {
    let _guard = state.writing()?;
    let dir = state.wow_dir()?;
    blocking(move || {
        if crate::core::platform::is_game_running() {
            return Err("Close WoW before toggling mods".into());
        }
        crate::core::mod_catalog::toggle(&dir, &id, enabled)
    })
    .await?;
    changed(&app, "gameMods");
    Ok(())
}
#[tauri::command]
pub async fn get_plugin_inventory(state: State<'_, AppState>) -> CmdResult<crate::core::plugin_versions::Inventory> {
    let settings = state.snapshot();
    blocking(move || Ok(crate::core::plugin_versions::inspect(&settings))).await
}

#[tauri::command]
pub async fn defender_removals(state: State<'_, AppState>, path: String) -> CmdResult<Vec<crate::core::defender::Removal>> {
    let dir = state.wow_dir()?;
    if dir != std::path::Path::new(path.trim()) {
        return Ok(Vec::new());
    }
    blocking(move || Ok(crate::core::defender::missing_dlls(&dir))).await
}

#[tauri::command]
pub async fn check_plugin_updates(
    app: AppHandle,
    path: String,
    refresh: bool,
) -> CmdResult<crate::core::plugin_versions::UpstreamCheck> {
    let cache = app.path().app_data_dir().map_err(|e| e.to_string())?;
    Ok(plugins::check(&PathBuf::from(path), &cache, refresh).await)
}
