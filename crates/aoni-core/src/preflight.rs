use std::path::Path;

use anyhow::{Context, Result, anyhow};
use serde::Serialize;

/// Outcome of checking a destination repository path before running a backup.
#[derive(Debug, Clone, Serialize)]
pub struct PreflightReport {
    pub path: String,
    pub reachable: bool,
    pub writable: bool,
    pub repo_initialized: bool,
    pub free_bytes: Option<u64>,
    pub total_bytes: Option<u64>,
}

/// Verify that a destination path (local, mounted drive like `P:\`, or UNC `\\nas\share`)
/// is reachable, writable, already initialized (when `require_initialized` is true),
/// and meets `min_free_bytes`.
pub fn check_destination(
    path_str: &str,
    min_free_bytes: Option<u64>,
    require_initialized: bool,
) -> Result<PreflightReport> {
    let path = Path::new(path_str);

    // 1. Ensure destination or its mount/root exists.
    if !path.exists() {
        if require_initialized {
            return Err(anyhow!(
                "destination '{}' is not accessible or does not exist (drive unmounted or network unreachable?)",
                path_str
            ));
        }
        std::fs::create_dir_all(path).with_context(|| {
            format!("destination '{}' could not be created or reached", path_str)
        })?;
    }

    // 2. Check repository initialization (`config` file in rustic/restic repository root).
    let repo_initialized = path.join("config").is_file();
    if require_initialized && !repo_initialized {
        return Err(anyhow!(
            "destination '{}' is reachable but does not contain an initialized repository (missing 'config'). Refusing to auto-initialize to protect against unmounted volumes.",
            path_str
        ));
    }

    // 3. Probe writability via a tiny temporary file that is immediately deleted.
    let probe_name = format!(".aoni-write-probe-{}", uuid::Uuid::new_v4());
    let probe_path = path.join(&probe_name);
    let writable = match std::fs::write(&probe_path, b"ok") {
        Ok(()) => {
            let _ = std::fs::remove_file(&probe_path);
            true
        }
        Err(e) => {
            return Err(anyhow!(
                "destination '{}' is not writable: {}",
                path_str,
                e
            ));
        }
    };

    // 4. Query free disk space (Windows native API, works on local drives, mounted drives, and UNC paths).
    let (free_bytes, total_bytes) = query_disk_space(path);

    if let (Some(required), Some(avail)) = (min_free_bytes, free_bytes) {
        if avail < required {
            return Err(anyhow!(
                "insufficient free space on '{}': available {} bytes < required {} bytes",
                path_str,
                avail,
                required
            ));
        }
    }

    Ok(PreflightReport {
        path: path_str.to_string(),
        reachable: true,
        writable,
        repo_initialized,
        free_bytes,
        total_bytes,
    })
}

#[cfg(windows)]
fn query_disk_space(path: &Path) -> (Option<u64>, Option<u64>) {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW;

    let wide: Vec<u16> = path
        .as_os_str()
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();

    let mut free_avail: u64 = 0;
    let mut total: u64 = 0;
    let mut total_free: u64 = 0;

    // SAFETY: `wide` is null-terminated UTF-16 and output pointers are valid stack locals.
    let ok = unsafe {
        GetDiskFreeSpaceExW(
            wide.as_ptr(),
            &mut free_avail as *mut u64,
            &mut total as *mut u64,
            &mut total_free as *mut u64,
        )
    };

    if ok != 0 {
        (Some(free_avail), Some(total))
    } else {
        (None, None)
    }
}

#[cfg(not(windows))]
fn query_disk_space(_path: &Path) -> (Option<u64>, Option<u64>) {
    (None, None)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preflight_detects_writable_and_missing_config() {
        let tmp = tempfile::tempdir().unwrap();
        let p = tmp.path().to_str().unwrap();

        // Fails when require_initialized=true and no `config` file exists.
        assert!(check_destination(p, None, true).is_err());

        // Succeeds when require_initialized=false.
        let rep = check_destination(p, Some(1024), false).unwrap();
        assert!(rep.reachable);
        assert!(rep.writable);
        assert!(!rep.repo_initialized);
        assert!(rep.free_bytes.unwrap_or(0) > 1024);

        // Create fake config file and verify initialized check passes.
        std::fs::write(tmp.path().join("config"), b"{}").unwrap();
        let rep2 = check_destination(p, None, true).unwrap();
        assert!(rep2.repo_initialized);
    }

    #[test]
    fn preflight_rejects_impossible_min_free_bytes() {
        let tmp = tempfile::tempdir().unwrap();
        let p = tmp.path().to_str().unwrap();
        assert!(check_destination(p, Some(u64::MAX), false).is_err());
    }
}
