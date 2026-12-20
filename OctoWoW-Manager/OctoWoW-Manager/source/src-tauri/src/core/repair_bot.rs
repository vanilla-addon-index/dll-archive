//! Generate the repair-bot overlay from the active client database.

use std::{fs, path::Path};
use wow_mpq::{Archive, ArchiveBuilder, FormatVersion};

pub const SLOT: &str = "patch-u.mpq";
pub(super) const TABLE: &str = r"DBFilesClient\CreatureSoundData.dbc";
const HEADER_BYTES: usize = 20;
const RECORD_BYTES: usize = 30 * 4;
const FOOTSTEP_OFFSET: usize = 9 * 4;
const REPAIR_BOT_ID: u32 = 72;

// Classic loads the numbered patches before the lettered patches, increasing
// within each group. The original patch and database archives are fallbacks.
fn patch_priority(name: &str) -> Option<u8> {
    match name {
        "dbc.mpq" => Some(0),
        "patch.mpq" => Some(1),
        _ => match name
            .strip_prefix("patch-")?
            .strip_suffix(".mpq")?
            .as_bytes()
        {
            [suffix] if suffix.is_ascii_alphanumeric() => Some(*suffix),
            _ => None,
        },
    }
}

pub fn muted_table(root: &Path) -> Result<Vec<u8>, String> {
    let mut archives = Vec::new();
    for entry in fs::read_dir(root.join("Data")).map_err(|e| format!("Couldn't read Data: {e}"))? {
        let path = entry.map_err(|e| e.to_string())?.path();
        let name = path
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .to_ascii_lowercase();
        if name != SLOT {
            if let Some(priority) = patch_priority(&name) {
                archives.push((priority, path));
            }
        }
    }
    archives.sort_unstable_by_key(|(priority, _)| std::cmp::Reverse(*priority));
    for (priority, path) in archives {
        let inspect = || -> wow_mpq::Result<Option<Vec<u8>>> {
            let mut archive = Archive::open(&path)?;
            if archive.find_file(TABLE)?.is_none() {
                return Ok(None);
            }
            archive.read_file(TABLE).map(Some)
        };
        if let Some(mut data) = inspect().map_err(|e| format!("{}: {e}", path.display()))? {
            if priority > b'u' {
                return Err(format!(
                    "{} already overrides the creature sound table",
                    path.display()
                ));
            }
            mute_repair_bot(&mut data)?;
            return Ok(data);
        }
    }
    Err("CreatureSoundData.dbc was not found in the client archives".into())
}

fn mute_repair_bot(data: &mut [u8]) -> Result<(), String> {
    let number = |offset| u32::from_le_bytes(data[offset..offset + 4].try_into().unwrap());
    if data.len() < HEADER_BYTES
        || &data[..4] != b"WDBC"
        || number(8) != 30
        || number(12) as usize != RECORD_BYTES
    {
        return Err("Unsupported CreatureSoundData.dbc layout".into());
    }
    let rows_end = (number(4) as usize)
        .checked_mul(RECORD_BYTES)
        .and_then(|size| HEADER_BYTES.checked_add(size))
        .filter(|end| end.checked_add(number(16) as usize) == Some(data.len()))
        .ok_or("Invalid CreatureSoundData.dbc length")?;
    let mut matches = data[HEADER_BYTES..rows_end]
        .as_chunks_mut::<RECORD_BYTES>()
        .0
        .iter_mut()
        .filter(|row| row[..4] == REPAIR_BOT_ID.to_le_bytes());
    let row = matches
        .next()
        .ok_or("Field Repair Bot 75B is missing from the client sound table")?;
    if matches.next().is_some() {
        return Err("Multiple sound records for Field Repair Bot 75B".into());
    }
    row[FOOTSTEP_OFFSET..FOOTSTEP_OFFSET + 4].fill(0);
    Ok(())
}

pub fn build_mpq(table: Vec<u8>) -> Result<Vec<u8>, String> {
    let scratch = super::util::scratch_dir(&std::env::temp_dir(), "repair-bot-mpq")?;
    let path = scratch.join(SLOT);
    let bytes = ArchiveBuilder::new()
        .add_file_data(table, TABLE)
        .version(FormatVersion::V1)
        .build(&path)
        .map_err(|e| e.to_string())
        .and_then(|_| fs::read(path).map_err(|e| e.to_string()));
    let _ = fs::remove_dir_all(scratch);
    bytes
}
