use crate::config::Settings;
use crate::core::updater::Updater;
use std::path::PathBuf;
use std::sync::{Mutex, OnceLock};
use tauri::{AppHandle, Manager};

pub struct AppState {
    pub settings: Mutex<Settings>,
    settings_path: PathBuf,
    operation: std::sync::Arc<tokio::sync::Mutex<()>>,
    pub updater: Updater,
    pub vulkan: OnceLock<crate::core::platform::VulkanStatus>,
}

impl AppState {
    pub fn load(app: &AppHandle) -> Result<Self, Box<dyn std::error::Error>> {
        let settings_path = app.path().app_config_dir()?.join("settings.json");
        Ok(Self {
            settings: Mutex::new(Settings::load(&settings_path)),
            settings_path,
            operation: Default::default(),
            updater: Updater::new(app.path().app_data_dir()?),
            vulkan: OnceLock::new(),
        })
    }

    pub fn snapshot(&self) -> Settings {
        self.settings.lock().unwrap().clone()
    }

    pub fn reserve(&self) -> Result<tokio::sync::OwnedMutexGuard<()>, String> {
        self.operation
            .clone()
            .try_lock_owned()
            .map_err(|_| "Wait for the current game operation to finish.".to_string())
    }
    pub fn writing(&self) -> Result<tokio::sync::OwnedMutexGuard<()>, String> {
        let guard = self.reserve()?;
        if crate::core::platform::is_game_running() {
            return Err("Close WoW before modifying game files.".into());
        }
        Ok(guard)
    }

    pub fn replace(&self, next: Settings) -> Result<(), String> {
        let mut current = self.settings.lock().unwrap();
        let _guard = if next.wow_dir != current.wow_dir {
            Some(self.reserve()?)
        } else {
            None
        };
        next.save(&self.settings_path).map_err(|e| e.to_string())?;
        if current.wow_dir != next.wow_dir {
            *self.updater.plan.lock().unwrap() = None;
        }
        *current = next;
        Ok(())
    }

    /// The configured game folder, or an error suitable for showing in the UI.
    pub fn wow_dir(&self) -> Result<PathBuf, String> {
        let dir = self.settings.lock().unwrap().wow_dir.trim().to_string();
        if dir.is_empty() {
            return Err("Set your WoW folder in Game Settings first.".into());
        }
        Ok(PathBuf::from(dir))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn active_operation_pins_folder_and_allows_staged_edits() {
        let root = crate::core::util::scratch_dir(&std::env::temp_dir(), "state-test").unwrap();
        let state = AppState {
            settings: Mutex::new(Settings {
                wow_dir: "first".into(),
                ..Default::default()
            }),
            settings_path: root.join("settings.json"),
            operation: Default::default(),
            updater: Updater::new(root.clone()),
            vulkan: OnceLock::new(),
        };
        let guard = state.reserve().unwrap();
        let mut settings = state.snapshot();
        settings.tweaks.farclip = 950;
        settings.pending_apply = true;
        state.replace(settings.clone()).unwrap();
        assert!(state.reserve().is_err());
        settings.wow_dir = "second".into();
        assert!(state.replace(settings.clone()).is_err());
        assert_eq!(state.snapshot().wow_dir, "first");
        assert!(state.snapshot().pending_apply);
        drop(guard);
        state.replace(settings).unwrap();
        assert_eq!(state.snapshot().wow_dir, "second");
        std::fs::remove_dir_all(root).unwrap();
    }
}
