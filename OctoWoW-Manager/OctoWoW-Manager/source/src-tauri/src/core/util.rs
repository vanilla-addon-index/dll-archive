//! Shared helpers: HTTP client, safe archive extraction,
//! and folder copy/replace that survives read-only files.

use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::Duration;

pub fn http() -> &'static reqwest::Client {
    static CLIENT: OnceLock<reqwest::Client> = OnceLock::new();
    CLIENT.get_or_init(|| {
        reqwest::Client::builder()
            .user_agent(concat!("OctoWoW-Manager/", env!("CARGO_PKG_VERSION")))
            .connect_timeout(Duration::from_secs(10))
            .timeout(Duration::from_secs(120))
            .build()
            .expect("http client")
    })
}

pub type Progress<'a> = &'a (dyn Fn(u64, u64, &str) + Sync);

pub async fn get_bytes(url: &str) -> Result<Vec<u8>, String> {
    transfer(url, "", &|_, _, _| {}).await
}

fn network_error(url: &str, e: reqwest::Error) -> String {
    let reason = if e.is_timeout() {
        "Request timed out"
    } else if e.is_connect() {
        "Connection failed. Check your network, proxy and DNS"
    } else {
        "Transfer interrupted"
    };
    format!("{}: {reason}", host_of(url))
}

fn status_error(url: &str, res: &reqwest::Response) -> String {
    let host = host_of(url);
    if res.status().as_u16() == 429
        || res.headers().get("x-ratelimit-remaining").is_some_and(|v| v == "0") && !res.status().is_success()
    {
        let wait = res
            .headers()
            .get("retry-after")
            .and_then(|v| v.to_str().ok())
            .and_then(|s| s.parse::<u64>().ok())
            .or_else(|| {
                res.headers()
                    .get("x-ratelimit-reset")?
                    .to_str()
                    .ok()?
                    .parse::<u64>()
                    .ok()
                    .map(|end| end.saturating_sub(now()))
            });
        return format!(
            "{host} rate limit reached. {}",
            wait.map_or("Try again later.".into(), |n| format!(
                "Retry in {} min.",
                n.div_ceil(60).max(1)
            ))
        );
    }
    format!("{host} answered HTTP {}", res.status())
}

async fn read_response(
    url: &str,
    mut response: reqwest::Response,
    file: &str,
    progress: Progress<'_>,
) -> Result<Vec<u8>, String> {
    if !response.status().is_success() {
        return Err(status_error(url, &response));
    }
    let total = response.content_length().unwrap_or(0);
    let mut data = Vec::new();
    while let Some(chunk) = response.chunk().await.map_err(|e| network_error(url, e))? {
        data.extend_from_slice(&chunk);
        progress(data.len() as u64, total, file);
    }
    Ok(data)
}
pub async fn transfer(url: &str, file: &str, progress: Progress<'_>) -> Result<Vec<u8>, String> {
    let response = http().get(url).send().await.map_err(|e| network_error(url, e))?;
    read_response(url, response, file, progress).await
}

fn now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}
fn fingerprint(data: &[u8]) -> String {
    use sha1::{Digest, Sha1};
    super::torrent::hex(&Sha1::digest(data))
}

#[derive(serde::Deserialize, serde::Serialize)]
struct Cached {
    checked: u64,
    etag: Option<String>,
    hash: String,
}

pub struct Downloads {
    root: PathBuf,
    refresh: bool,
    seen: std::collections::HashMap<String, Result<Vec<u8>, String>>,
}

impl Downloads {
    pub fn new(cache: &Path, refresh: bool) -> Self {
        Self {
            root: cache.join("releases"),
            refresh,
            seen: Default::default(),
        }
    }
    pub async fn get(&mut self, url: &str, key: &str, file: &str, progress: Progress<'_>) -> Result<Vec<u8>, String> {
        let id = fingerprint(format!("{url}\n{key}").as_bytes());
        if let Some(result) = self.seen.get(&id) {
            return result.clone();
        }
        let result = self.fetch(url, &id, !key.is_empty(), file, progress).await;
        self.seen.insert(id, result.clone());
        result
    }
    async fn fetch(&self, url: &str, id: &str, versioned: bool, file: &str, progress: Progress<'_>) -> Result<Vec<u8>, String> {
        static LOCKS: [tokio::sync::Mutex<()>; 6] = [const { tokio::sync::Mutex::const_new(()) }; 6];
        let _guard = LOCKS[id.as_bytes()[0] as usize % LOCKS.len()].lock().await;
        let path = self.root.join(id);
        let meta = path.with_extension("json");
        let old = std::fs::read(&meta)
            .ok()
            .and_then(|v| serde_json::from_slice::<Cached>(&v).ok())
            .and_then(|m| std::fs::read(&path).ok().filter(|b| fingerprint(b) == m.hash).map(|b| (m, b)));
        let mut req = http().get(url);
        if file.is_empty() {
            req = req.timeout(Duration::from_secs(18));
        }
        if let Some((m, b)) = &old {
            if versioned || !self.refresh && now().checked_sub(m.checked).is_some_and(|age| age < 600) {
                return Ok(b.clone());
            }
            if let Some(tag) = &m.etag {
                req = req.header("If-None-Match", tag);
            }
        }
        let response = req.send().await.map_err(|e| network_error(url, e))?;
        let (info, data) = if response.status() == 304 {
            let (mut m, b) = old.ok_or("Source returned no data")?;
            m.checked = now();
            (m, b)
        } else {
            let etag = response.headers().get("etag").and_then(|v| v.to_str().ok()).map(String::from);
            let data = read_response(url, response, file, progress).await?;
            let m = Cached {
                checked: now(),
                etag,
                hash: fingerprint(&data),
            };
            std::fs::create_dir_all(&self.root).map_err(|e| format!("Cannot create download cache: {e}"))?;
            let tmp = path.with_extension("tmp");
            std::fs::write(&tmp, &data)
                .and_then(|_| std::fs::rename(tmp, &path))
                .map_err(|e| format!("Download could not be saved. Check disk space and security alerts. {e}"))?;
            (m, data)
        };
        if let Ok(bytes) = serde_json::to_vec(&info) {
            let _ = std::fs::write(meta, bytes);
        }
        Ok(data)
    }
}

fn host_of(url: &str) -> &str {
    url.split("://").nth(1).and_then(|r| r.split('/').next()).unwrap_or(url)
}

/// Removes a directory tree, clearing read-only flags first (git objects, etc.).
pub fn remove_dir_force(path: &Path) -> std::io::Result<()> {
    if !path.exists() {
        return Ok(());
    }
    if std::fs::remove_dir_all(path).is_ok() {
        return Ok(());
    }
    fn clear(p: &Path) {
        if let Ok(meta) = std::fs::symlink_metadata(p) {
            let mut perms = meta.permissions();
            #[allow(clippy::permissions_set_readonly_false)]
            perms.set_readonly(false);
            let _ = std::fs::set_permissions(p, perms);
            if meta.is_dir() {
                for e in std::fs::read_dir(p).into_iter().flatten().flatten() {
                    clear(&e.path());
                }
            }
        }
    }
    clear(path);
    std::fs::remove_dir_all(path)
}

/// Recursively copies `src` into `dest`, overwriting files.
pub fn copy_dir(src: &Path, dest: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(dest)?;
    for e in std::fs::read_dir(src)? {
        let e = e?;
        let to = dest.join(e.file_name());
        if e.file_type()?.is_dir() {
            copy_dir(&e.path(), &to)?;
        } else {
            std::fs::copy(e.path(), to)?;
        }
    }
    Ok(())
}

/// Reads one file out of a .tar.gz by its path inside the archive.
pub fn read_from_targz(bytes: &[u8], wanted: &str) -> Result<Vec<u8>, String> {
    let mut archive = tar::Archive::new(flate2::read::GzDecoder::new(bytes));
    for entry in archive.entries().map_err(|e| e.to_string())? {
        let mut entry = entry.map_err(|e| e.to_string())?;
        let path = entry.path().map_err(|e| e.to_string())?.to_string_lossy().replace('\\', "/");
        if path.trim_start_matches("./") == wanted {
            let mut out = Vec::new();
            entry.read_to_end(&mut out).map_err(|e| e.to_string())?;
            return Ok(out);
        }
    }
    Err(format!("{wanted} not found in archive"))
}

/// Unique scratch folder next to `near` (same volume, so renames are cheap).
pub fn scratch_dir(near: &Path, tag: &str) -> Result<PathBuf, String> {
    let nanos = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_nanos());
    let dir = near.join(format!(".octowow-{tag}-{nanos:x}"));
    std::fs::create_dir_all(near).map_err(|e| e.to_string())?;
    std::fs::create_dir(&dir).map_err(|e| e.to_string())?;
    Ok(dir)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;
    #[tokio::test]
    async fn cached_download_survives_restart_and_interrupted_refresh() {
        let dir = scratch_dir(&std::env::temp_dir(), "download-test").unwrap();
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/release", listener.local_addr().unwrap());
        let server = std::thread::spawn(move || {
            for body in ["complete", "short"] {
                let (mut socket, _) = listener.accept().unwrap();
                let mut buf = [0; 1024];
                let _ = socket.read(&mut buf).unwrap();
                write!(
                    socket,
                    "HTTP/1.1 200 OK\r\nContent-Length: 8\r\nConnection: close\r\n\r\n{body}"
                )
                .unwrap();
            }
        });
        let mut first = Downloads::new(&dir, true);
        for _ in 0..2 {
            assert_eq!(first.get(&url, "", "", &|_, _, _| {}).await.unwrap(), b"complete");
        }
        assert!(Downloads::new(&dir, true).get(&url, "", "", &|_, _, _| {}).await.is_err());
        server.join().unwrap();
        assert_eq!(
            Downloads::new(&dir, false).get(&url, "", "", &|_, _, _| {}).await.unwrap(),
            b"complete"
        );
        std::fs::remove_dir_all(dir).unwrap();
    }
}
