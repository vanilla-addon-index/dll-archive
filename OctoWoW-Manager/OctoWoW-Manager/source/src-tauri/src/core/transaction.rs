use super::{
    mod_catalog::{moves, secure},
    plugins, util,
};
use crate::config::Settings;
use sha1::{Digest, Sha1};
use std::{
    collections::BTreeMap,
    fs, io,
    path::{Path, PathBuf},
};

const LAST: &str = ".octowow-mods/last-apply";
pub const APPLIED: &str = ".octowow-mods/applied.json";
type Changes = BTreeMap<String, (Option<String>, Option<String>)>;

fn err(e: io::Error) -> String {
    e.to_string()
}

fn allowed(rel: &str) -> bool {
    matches!(
        rel,
        "WoW_Tweaked.exe"
            | "VanillaFixes.exe"
            | "VfPatcher.dll"
            | "dlls.txt"
            | "dxvk.conf"
            | "d3d9.dll"
            | "d3d9.dll.off"
            | "SuperWoWhook.dll.off"
            | "PurpleWowLogo.ico"
            | "Play Modernized WoW.lnk"
            | "WDB"
            | ".octowow-wdb-blocker"
            | "WTF/Config.wtf"
            | APPLIED
            | "Data/Interface/GlueXML/AutoLogin.lua"
            | "Data/Interface/GlueXML/AutoLogin.xml"
            | "Data/Interface/GlueXML/GlueXML.toc"
            | ".octowow-mods/legacy/NampowerSettings"
    ) || rel.eq_ignore_ascii_case("Interface/AddOns/NampowerSettings")
        || plugins::catalog().iter().any(|p| {
            rel == p.file
                || rel == format!(".octowow-mods/companions/{}.txt", p.file)
                || rel == format!(".octowow-mods/dll-versions/{}.json", p.file)
                || p.companion_addon
                    .is_some_and(|name| rel.eq_ignore_ascii_case(&format!("Interface/AddOns/{name}")))
        })
}

pub fn digest(path: &Path) -> Result<Option<String>, String> {
    let meta = match fs::symlink_metadata(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        other => other.map_err(err)?,
    };
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        if meta.file_attributes() & 0x400 != 0 {
            return Err("Linked folder or file".into());
        }
    }
    let mut hash = Sha1::new();
    if meta.is_file() {
        hash.update([0]);
        hash.update(fs::read(path).map_err(err)?);
    } else if meta.is_dir() {
        hash.update([1]);
        let mut entries = fs::read_dir(path).map_err(err)?.collect::<Result<Vec<_>, _>>().map_err(err)?;
        entries.sort_by_key(|e| e.file_name());
        for entry in entries {
            hash.update(entry.file_name().as_encoded_bytes());
            hash.update([0]);
            hash.update(digest(&entry.path())?.ok_or("Folder contents changed while reading")?);
        }
    } else {
        return Err(format!("Refusing special file {}", path.display()));
    }
    Ok(Some(super::torrent::hex(&hash.finalize())))
}

pub struct Stage<'a> {
    root: &'a Path,
    work: PathBuf,
    pub dir: PathBuf,
    before: BTreeMap<String, Option<String>>,
    retain: bool,
}
impl Drop for Stage<'_> {
    fn drop(&mut self) {
        if !self.retain {
            let _ = fs::remove_dir_all(&self.work);
        }
    }
}
impl<'a> Stage<'a> {
    pub fn new(root: &'a Path) -> Result<Self, String> {
        secure(root, LAST)?;
        let work = util::scratch_dir(root, "apply")?;
        let dir = work.join("new");
        fs::create_dir(&dir).map_err(err)?;
        Ok(Self {
            root,
            dir,
            work,
            before: BTreeMap::new(),
            retain: false,
        })
    }
    pub fn track(&mut self, rel: &str, copy: bool) -> Result<(), String> {
        if !allowed(rel) {
            return Err(format!("Unexpected Apply path: {rel}"));
        }
        if self.before.contains_key(rel) {
            return Ok(());
        }
        secure(self.root, rel)?;
        let origin = self.root.join(rel);
        let target = self.dir.join(rel);
        let hash = digest(&origin)?;
        fs::create_dir_all(target.parent().unwrap()).map_err(err)?;
        if copy && hash.is_some() {
            if origin.is_dir() {
                util::copy_dir(&origin, &target).map_err(err)?;
            } else {
                fs::copy(origin, target).map_err(err)?;
            }
        }
        self.before.insert(rel.into(), hash);
        Ok(())
    }
    pub fn commit(mut self) -> Result<(), String> {
        let mut changes = Changes::new();
        let mut ops = Vec::new();
        let backup = self.work.join("backup");
        fs::create_dir(&backup).map_err(err)?;
        for (rel, before) in &self.before {
            let live = self.root.join(rel);
            let new = self.dir.join(rel);
            let after = digest(&new)?;
            if &after == before {
                continue;
            }
            if &digest(&live)? != before {
                return Err(format!("{rel} changed during Apply. Try again."));
            }
            if before.is_some() {
                ops.push((live.clone(), backup.join(rel)));
            }
            if after.is_some() {
                ops.push((new, live));
            }
            changes.insert(rel.clone(), (before.clone(), after));
        }
        if ops.is_empty() {
            return Ok(());
        }
        fs::write(
            backup.join("changes.json"),
            serde_json::to_vec(&changes).map_err(|e| e.to_string())?,
        )
        .map_err(err)?;
        let last = self.root.join(LAST);
        if last.exists() {
            if !last.join("changes.json").is_file() {
                return Err("Backup location already in use".into());
            }
            ops.push((last.clone(), self.work.join("previous")));
        }
        ops.push((backup, last));
        self.finish(ops)
    }
    fn finish(&mut self, ops: Vec<(PathBuf, PathBuf)>) -> Result<(), String> {
        if super::platform::is_game_running() {
            return Err("Close WoW before changing game files".into());
        }
        if let Err(e) = moves(self.root, &ops) {
            self.retain = true;
            return Err(format!("{e}. Recovery files kept in {}", self.work.display()));
        }
        Ok(())
    }
}

pub fn applied(root: &Path) -> Option<Settings> {
    serde_json::from_slice(&fs::read(root.join(APPLIED)).ok()?).ok()
}
pub fn has_backup(root: &Path) -> bool {
    root.join(LAST).join("changes.json").is_file()
}

pub fn restore(root: &Path) -> Result<Option<Settings>, String> {
    let mut stage = Stage::new(root)?;
    let backup = root.join(LAST);
    let changes: Changes =
        serde_json::from_slice(&fs::read(backup.join("changes.json")).map_err(err)?).map_err(|e| e.to_string())?;
    let mut ops = Vec::new();
    for (rel, (before, after)) in changes {
        if !allowed(&rel) {
            return Err("Unrecognized backup entry".into());
        }
        secure(root, &rel)?;
        secure(&backup, &rel)?;
        let current = root.join(&rel);
        let saved = backup.join(&rel);
        if digest(&current)? != after || digest(&saved)? != before {
            return Err(format!("{rel} changed since Apply. Restore stopped to protect your files."));
        }
        if after.is_some() {
            ops.push((current.clone(), stage.work.join("undo").join(&rel)));
        }
        if before.is_some() {
            ops.push((saved, current));
        }
    }
    ops.push((backup, stage.work.join("used")));
    stage.finish(ops)?;
    Ok(applied(root))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn failed_commit_restores_files_and_preserves_existing_backup() {
        let root = util::scratch_dir(&std::env::temp_dir(), "rollback-apply").unwrap();
        fs::write(root.join("dlls.txt"), b"initial").unwrap();
        let mut stage = Stage::new(&root).unwrap();
        stage.track("dlls.txt", false).unwrap();
        fs::write(stage.dir.join("dlls.txt"), b"working").unwrap();
        stage.commit().unwrap();
        let mut stage = Stage::new(&root).unwrap();
        stage.track("dlls.txt", false).unwrap();
        fs::write(stage.dir.join("dlls.txt"), b"broken").unwrap();
        fs::create_dir(stage.work.join("previous")).unwrap();
        fs::write(stage.work.join("previous/blocked"), b"block backup rotation").unwrap();
        assert!(stage.commit().is_err());
        assert_eq!(fs::read(root.join("dlls.txt")).unwrap(), b"working");
        restore(&root).unwrap();
        assert_eq!(fs::read(root.join("dlls.txt")).unwrap(), b"initial");
        fs::remove_dir_all(root).unwrap();
    }
}
