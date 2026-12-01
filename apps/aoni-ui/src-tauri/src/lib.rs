use std::path::{Path, PathBuf};

use aoni_core::{
    CheckReport, FileEntry, LogEntry, OsCredentialStore, RepositoryConfig, RestoreReport,
    RetentionPolicy, ScheduleConfig, SnapshotSummary, Store, TaskConfig, TaskRunRecord,
    open_engine_for_repo, register_repository, run_task,
};
use base64::Engine as _;
use serde::{Deserialize, Serialize};
use tauri::async_runtime::spawn_blocking;

fn open_default_store() -> Result<Store, String> {
    let path = Store::default_db_path().map_err(|e| e.to_string())?;
    Store::open(&path).map_err(|e| e.to_string())
}

#[derive(Debug, Deserialize)]
pub struct AddRepositoryInput {
    pub name: String,
    pub path: String,
    pub zstd_level: Option<i32>,
    pub min_free_mib: Option<u64>,
    pub cache_dir: Option<String>,
    pub recovery_key: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct AddRepositoryResponse {
    pub repository: RepositoryConfig,
    pub recovery_key: String,
}

#[derive(Debug, Deserialize)]
pub struct SaveTaskInput {
    pub id: Option<String>,
    pub name: String,
    pub enabled: bool,
    pub sources: Vec<String>,
    pub excludes: Vec<String>,
    pub follow_symlinks: bool,
    pub use_vss: bool,
    pub repository_ids: Vec<String>,
    pub schedule: ScheduleConfig,
    pub retention: RetentionPolicy,
    pub pre_hooks: Vec<aoni_core::HookConfig>,
    pub post_hooks: Vec<aoni_core::HookConfig>,
}

#[derive(Debug, Serialize)]
pub struct FilePreviewResponse {
    pub kind: String, // "text" | "image" | "binary"
    pub mime: String,
    pub content: String,
    pub bytes_read: usize,
    pub total_size: u64,
    pub truncated: bool,
    pub duration_ms: f64,
}

#[derive(Debug, Serialize)]
pub struct OpenFileResponse {
    pub temp_path: String,
    pub size: u64,
    pub duration_ms: f64,
}

// ---- Repositories ----

#[tauri::command]
async fn list_repositories() -> Result<Vec<RepositoryConfig>, String> {
    spawn_blocking(|| {
        let store = open_default_store()?;
        store.list_repositories().map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn add_repository(input: AddRepositoryInput) -> Result<AddRepositoryResponse, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let (repository, recovery_key) = register_repository(
            &store,
            &creds,
            input.name,
            input.path,
            input.zstd_level.unwrap_or(3),
            input.min_free_mib.map(|m| m * 1024 * 1024),
            input.cache_dir,
            input.recovery_key.filter(|k| !k.trim().is_empty()),
        )
        .map_err(|e| e.to_string())?;
        Ok(AddRepositoryResponse {
            repository,
            recovery_key,
        })
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn delete_repository(id: String) -> Result<bool, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        store.delete_repository(&id).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn check_repository(repo_id: String, read_data: bool) -> Result<CheckReport, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(&repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Repositorio '{repo_id}' no encontrado"))?;
        let engine = open_engine_for_repo(&repo, &creds).map_err(|e| e.to_string())?;
        engine.check(read_data).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

// ---- Tasks ----

#[tauri::command]
async fn list_tasks() -> Result<Vec<TaskConfig>, String> {
    spawn_blocking(|| {
        let store = open_default_store()?;
        store.list_tasks().map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn save_task(input: SaveTaskInput) -> Result<TaskConfig, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let now = jiff::Timestamp::now().to_string();
        let (id, created_at) = match input.id {
            Some(existing_id) => {
                let created = store
                    .get_task(&existing_id)
                    .map_err(|e| e.to_string())?
                    .map(|t| t.created_at)
                    .unwrap_or_else(|| now.clone());
                (existing_id, created)
            }
            None => (uuid::Uuid::new_v4().to_string(), now.clone()),
        };

        let task = TaskConfig {
            id,
            name: input.name.trim().to_string(),
            enabled: input.enabled,
            sources: input
                .sources
                .into_iter()
                .map(|s| s.trim().to_string())
                .filter(|s| !s.is_empty())
                .collect(),
            excludes: input
                .excludes
                .into_iter()
                .map(|s| s.trim().to_string())
                .filter(|s| !s.is_empty())
                .collect(),
            follow_symlinks: input.follow_symlinks,
            use_vss: input.use_vss,
            repository_ids: input.repository_ids,
            schedule: input.schedule,
            retention: input.retention,
            pre_hooks: input.pre_hooks,
            post_hooks: input.post_hooks,
            created_at,
            updated_at: now,
        };
        store.upsert_task(&task).map_err(|e| e.to_string())?;
        Ok(task)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn delete_task(id: String) -> Result<bool, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        store.delete_task(&id).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn run_task_now(task_id: String) -> Result<TaskRunRecord, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        run_task(&store, &creds, &task_id).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

// ---- Runs & Logs ----

#[tauri::command]
async fn list_runs(task_id: Option<String>, limit: Option<usize>) -> Result<Vec<TaskRunRecord>, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        store
            .list_runs(task_id.as_deref(), limit.unwrap_or(50))
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn list_run_logs(run_id: String) -> Result<Vec<LogEntry>, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        store.list_logs(&run_id).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

// ---- Snapshot Explorer & Zero-Extract Preview / Open / Restore ----

#[tauri::command]
async fn list_snapshots(repo_id: String) -> Result<Vec<SnapshotSummary>, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(&repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Repositorio '{repo_id}' no encontrado"))?;
        let engine = open_engine_for_repo(&repo, &creds).map_err(|e| e.to_string())?;
        engine.list_snapshots().map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn list_snapshot_files(
    repo_id: String,
    snapshot_id: String,
    subpath: Option<String>,
    recursive: bool,
) -> Result<Vec<FileEntry>, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(&repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Repositorio '{repo_id}' no encontrado"))?;
        let engine = open_engine_for_repo(&repo, &creds).map_err(|e| e.to_string())?;
        engine
            .list_files(&snapshot_id, subpath.as_deref(), recursive)
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

fn image_mime_for_ext(path: &str) -> Option<&'static str> {
    let ext = Path::new(path)
        .extension()
        .and_then(|s| s.to_str())?
        .to_ascii_lowercase();
    match ext.as_str() {
        "png" => Some("image/png"),
        "jpg" | "jpeg" => Some("image/jpeg"),
        "gif" => Some("image/gif"),
        "webp" => Some("image/webp"),
        "bmp" => Some("image/bmp"),
        "svg" => Some("image/svg+xml"),
        _ => None,
    }
}

#[tauri::command]
async fn preview_snapshot_file(
    repo_id: String,
    snapshot_id: String,
    file_path: String,
) -> Result<FilePreviewResponse, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(&repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Repositorio '{repo_id}' no encontrado"))?;
        let engine = open_engine_for_repo(&repo, &creds).map_err(|e| e.to_string())?;

        let img_mime = image_mime_for_ext(&file_path);
        // Allow up to 4 MiB in-memory preview for images, 128 KiB for text/code previews.
        let max_bytes = if img_mime.is_some() {
            4 * 1024 * 1024
        } else {
            128 * 1024
        };

        let (bytes, total_size, dur) = engine
            .read_file_bytes(&snapshot_id, &file_path, 0, max_bytes)
            .map_err(|e| e.to_string())?;

        let duration_ms = dur.as_secs_f64() * 1000.0;
        let bytes_read = bytes.len();
        let truncated = (bytes_read as u64) < total_size;

        if let Some(mime) = img_mime {
            if !truncated {
                let b64 = base64::engine::general_purpose::STANDARD.encode(&bytes);
                return Ok(FilePreviewResponse {
                    kind: "image".into(),
                    mime: mime.into(),
                    content: format!("data:{mime};base64,{b64}"),
                    bytes_read,
                    total_size,
                    truncated: false,
                    duration_ms,
                });
            }
        }

        // Heuristic: if sample contains null bytes, treat as binary (offer "Abrir con app asociada").
        let has_nul = bytes.iter().take(4096).any(|&b| b == 0);
        if has_nul {
            return Ok(FilePreviewResponse {
                kind: "binary".into(),
                mime: "application/octet-stream".into(),
                content: String::new(),
                bytes_read,
                total_size,
                truncated,
                duration_ms,
            });
        }

        Ok(FilePreviewResponse {
            kind: "text".into(),
            mime: "text/plain".into(),
            content: String::from_utf8_lossy(&bytes).to_string(),
            bytes_read,
            total_size,
            truncated,
            duration_ms,
        })
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn open_snapshot_file(
    repo_id: String,
    snapshot_id: String,
    file_path: String,
) -> Result<OpenFileResponse, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(&repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Repositorio '{repo_id}' no encontrado"))?;
        let engine = open_engine_for_repo(&repo, &creds).map_err(|e| e.to_string())?;

        let (temp_path, size, dur) = engine
            .extract_file_ephemeral(&snapshot_id, &file_path)
            .map_err(|e| e.to_string())?;

        let path_str = temp_path.to_string_lossy().to_string();

        #[cfg(windows)]
        {
            std::process::Command::new("cmd")
                .args(["/C", "start", "", &path_str])
                .spawn()
                .map_err(|e| format!("No se pudo abrir el archivo con Windows: {e}"))?;
        }
        #[cfg(not(windows))]
        {
            std::process::Command::new("xdg-open")
                .arg(&path_str)
                .spawn()
                .map_err(|e| format!("No se pudo abrir el archivo: {e}"))?;
        }

        Ok(OpenFileResponse {
            temp_path: path_str,
            size,
            duration_ms: dur.as_secs_f64() * 1000.0,
        })
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn restore_snapshot(
    repo_id: String,
    snapshot_id: String,
    subpath: Option<String>,
    destination: String,
) -> Result<RestoreReport, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(&repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Repositorio '{repo_id}' no encontrado"))?;
        let engine = open_engine_for_repo(&repo, &creds).map_err(|e| e.to_string())?;
        let dest_path = PathBuf::from(destination);
        engine
            .restore(&snapshot_id, subpath.as_deref(), &dest_path)
            .map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn export_config_file(destination: String) -> Result<String, String> {
    spawn_blocking(move || {
        let store = open_default_store()?;
        let bundle = store.export_config().map_err(|e| e.to_string())?;
        let json = serde_json::to_string_pretty(&bundle).map_err(|e| e.to_string())?;
        std::fs::write(&destination, json).map_err(|e| e.to_string())?;
        Ok(bundle.sha256)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .invoke_handler(tauri::generate_handler![
            list_repositories,
            add_repository,
            delete_repository,
            check_repository,
            list_tasks,
            save_task,
            delete_task,
            run_task_now,
            list_runs,
            list_run_logs,
            list_snapshots,
            list_snapshot_files,
            preview_snapshot_file,
            open_snapshot_file,
            restore_snapshot,
            export_config_file,
        ])
        .run(tauri::generate_context!())
        .expect("error while running AoniBackup");
}
