use std::collections::{HashMap, HashSet};
use std::path::PathBuf;
use std::sync::{Arc, Mutex, mpsc};
use std::time::Duration;

use aoni_core::{
    CheckReport, FileEntry, LogEntry, OpenedRepo, OsCredentialStore, RepositoryConfig,
    RestoreReport, SnapshotSummary, Store, TaskRunRecord, open_engine_for_repo,
    register_repository, run_task, scheduler,
};
use eframe::egui;
use jiff::Timestamp;
use jiff::tz::TimeZone;

pub fn open_default_store() -> anyhow::Result<Store> {
    let path = Store::default_db_path()?;
    Store::open(&path)
}

#[derive(Debug)]
pub enum PreviewContent {
    Text { text: String, truncated: bool },
    Image { width: usize, height: usize, rgba: Vec<u8> },
    Binary,
}

#[derive(Debug)]
pub struct PreviewData {
    pub path: String,
    pub total_size: u64,
    pub duration_ms: f64,
    pub content: PreviewContent,
}

pub enum WorkRequest {
    RunTask {
        task_id: String,
        scheduled: bool,
    },
    AddRepository {
        name: String,
        path: String,
        zstd_level: i32,
        min_free_mib: Option<u64>,
        recovery_key: Option<String>,
        auto_select_in_task: bool,
    },
    CheckRepository {
        repo_id: String,
        repo_name: String,
        read_data: bool,
    },
    LoadSnapshots {
        repo_id: String,
        force_reopen: bool,
    },
    LoadFiles {
        repo_id: String,
        snapshot_id: String,
    },
    PreviewFile {
        repo_id: String,
        snapshot_id: String,
        file_path: String,
    },
    OpenFile {
        repo_id: String,
        snapshot_id: String,
        file_path: String,
    },
    Restore {
        repo_id: String,
        snapshot_id: String,
        subpath: Option<String>,
        destination: PathBuf,
    },
    LoadRunLogs {
        run_id: String,
    },
}

pub enum WorkResponse {
    TaskStarted {
        task_id: String,
        task_name: String,
        scheduled: bool,
    },
    TaskFinished {
        task_id: String,
        result: Result<TaskRunRecord, String>,
    },
    RepositoryAdded {
        result: Result<(RepositoryConfig, String), String>,
        auto_select_in_task: bool,
    },
    CheckFinished {
        repo_id: String,
        repo_name: String,
        result: Result<CheckReport, String>,
    },
    SnapshotsLoaded {
        repo_id: String,
        result: Result<Vec<SnapshotSummary>, String>,
    },
    FilesLoaded {
        repo_id: String,
        snapshot_id: String,
        result: Result<Vec<FileEntry>, String>,
    },
    PreviewLoaded {
        result: Result<PreviewData, String>,
    },
    FileOpened {
        result: Result<(PathBuf, u64, f64), String>,
    },
    RestoreFinished {
        result: Result<RestoreReport, String>,
    },
    RunLogsLoaded {
        run_id: String,
        result: Result<Vec<LogEntry>, String>,
    },
}

fn is_image_ext(path: &str) -> bool {
    std::path::Path::new(path)
        .extension()
        .and_then(|s| s.to_str())
        .map(|ext| {
            matches!(
                ext.to_ascii_lowercase().as_str(),
                "png" | "jpg" | "jpeg" | "gif" | "bmp" | "webp"
            )
        })
        .unwrap_or(false)
}

fn get_or_open_repo<'a>(
    cache: &'a mut HashMap<String, OpenedRepo>,
    creds: &OsCredentialStore,
    repo_id: &str,
    force: bool,
) -> Result<&'a OpenedRepo, String> {
    if force {
        cache.remove(repo_id);
    }
    if !cache.contains_key(repo_id) {
        let store = open_default_store().map_err(|e| e.to_string())?;
        let cfg = store
            .get_repository(repo_id)
            .map_err(|e| e.to_string())?
            .ok_or_else(|| format!("Destino '{repo_id}' no encontrado"))?;
        let eng = open_engine_for_repo(&cfg, creds).map_err(|e| e.to_string())?;
        let opened = eng.open_cached().map_err(|e| e.to_string())?;
        cache.insert(repo_id.to_string(), opened);
    }
    Ok(cache.get(repo_id).expect("just inserted"))
}

pub struct WorkerBridge {
    pub tx: mpsc::Sender<WorkRequest>,
    pub rx: mpsc::Receiver<WorkResponse>,
}

impl WorkerBridge {
    pub fn spawn(ctx: egui::Context) -> Self {
        let (req_tx, req_rx) = mpsc::channel::<WorkRequest>();
        let (res_tx, res_rx) = mpsc::channel::<WorkResponse>();

        let active_tasks: Arc<Mutex<HashSet<String>>> = Arc::new(Mutex::new(HashSet::new()));
        let backup_lock: Arc<Mutex<()>> = Arc::new(Mutex::new(()));

        // 1. Main interactive worker (holds in-memory OpenedRepo cache for instant Explorer clicks!)
        let res_tx_main = res_tx.clone();
        let ctx_main = ctx.clone();
        let active_main = Arc::clone(&active_tasks);
        let lock_main = Arc::clone(&backup_lock);

        std::thread::spawn(move || {
            let mut repo_cache: HashMap<String, OpenedRepo> = HashMap::new();
            let creds = OsCredentialStore::new();

            while let Ok(req) = req_rx.recv() {
                match req {
                    WorkRequest::RunTask { task_id, scheduled } => {
                        let active_c = Arc::clone(&active_main);
                        let lock_c = Arc::clone(&lock_main);
                        let tx_c = res_tx_main.clone();
                        let ctx_c = ctx_main.clone();
                        // Spawn backup on its own thread so Explorer remains instant even while backing up!
                        std::thread::spawn(move || {
                            let store = match open_default_store() {
                                Ok(s) => s,
                                Err(e) => {
                                    let _ = tx_c.send(WorkResponse::TaskFinished {
                                        task_id,
                                        result: Err(e.to_string()),
                                    });
                                    ctx_c.request_repaint();
                                    return;
                                }
                            };
                            let task_name = store
                                .get_task(&task_id)
                                .ok()
                                .flatten()
                                .map(|t| t.name)
                                .unwrap_or_else(|| task_id.clone());

                            {
                                let mut set = active_c.lock().unwrap_or_else(|p| p.into_inner());
                                if !set.insert(task_id.clone()) {
                                    return;
                                }
                            }
                            let _ = tx_c.send(WorkResponse::TaskStarted {
                                task_id: task_id.clone(),
                                task_name,
                                scheduled,
                            });
                            ctx_c.request_repaint();

                            let res = {
                                let _guard = lock_c.lock().unwrap_or_else(|p| p.into_inner());
                                let creds = OsCredentialStore::new();
                                run_task(&store, &creds, &task_id).map_err(|e| e.to_string())
                            };

                            {
                                let mut set = active_c.lock().unwrap_or_else(|p| p.into_inner());
                                set.remove(&task_id);
                            }
                            let _ = tx_c.send(WorkResponse::TaskFinished {
                                task_id,
                                result: res,
                            });
                            ctx_c.request_repaint();
                        });
                    }
                    WorkRequest::AddRepository {
                        name,
                        path,
                        zstd_level,
                        min_free_mib,
                        recovery_key,
                        auto_select_in_task,
                    } => {
                        let res = (|| {
                            let store = open_default_store()?;
                            register_repository(
                                &store,
                                &creds,
                                name,
                                path,
                                zstd_level,
                                min_free_mib.map(|m| m * 1024 * 1024),
                                None,
                                recovery_key,
                            )
                        })()
                        .map_err(|e| e.to_string());
                        let _ = res_tx_main.send(WorkResponse::RepositoryAdded {
                            result: res,
                            auto_select_in_task,
                        });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::CheckRepository {
                        repo_id,
                        repo_name,
                        read_data,
                    } => {
                        let res = (|| {
                            let store = open_default_store()?;
                            let cfg = store
                                .get_repository(&repo_id)?
                                .ok_or_else(|| anyhow::anyhow!("Destino no encontrado"))?;
                            let eng = open_engine_for_repo(&cfg, &creds)?;
                            eng.check(read_data)
                        })()
                        .map_err(|e| e.to_string());
                        let _ = res_tx_main.send(WorkResponse::CheckFinished {
                            repo_id,
                            repo_name,
                            result: res,
                        });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::LoadSnapshots {
                        repo_id,
                        force_reopen,
                    } => {
                        let res = get_or_open_repo(&mut repo_cache, &creds, &repo_id, force_reopen)
                            .and_then(|r| r.list_snapshots().map_err(|e| e.to_string()));
                        let _ = res_tx_main.send(WorkResponse::SnapshotsLoaded {
                            repo_id,
                            result: res,
                        });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::LoadFiles {
                        repo_id,
                        snapshot_id,
                    } => {
                        let res = get_or_open_repo(&mut repo_cache, &creds, &repo_id, false)
                            .and_then(|r| r.list_files(&snapshot_id, None, true).map_err(|e| e.to_string()));
                        let _ = res_tx_main.send(WorkResponse::FilesLoaded {
                            repo_id,
                            snapshot_id,
                            result: res,
                        });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::PreviewFile {
                        repo_id,
                        snapshot_id,
                        file_path,
                    } => {
                        let res = (|| -> Result<PreviewData, String> {
                            let repo = get_or_open_repo(&mut repo_cache, &creds, &repo_id, false)?;
                            let want_img = is_image_ext(&file_path);
                            let max_bytes = if want_img { 4 * 1024 * 1024 } else { 128 * 1024 };
                            let (bytes, total_size, dur) = repo
                                .read_file_bytes(&snapshot_id, &file_path, 0, max_bytes)
                                .map_err(|e| e.to_string())?;
                            let duration_ms = dur.as_secs_f64() * 1000.0;
                            let truncated = (bytes.len() as u64) < total_size;

                            if want_img && !truncated {
                                if let Ok(img) = image::load_from_memory(&bytes) {
                                    let rgba_img = img.to_rgba8();
                                    let (w, h) = rgba_img.dimensions();
                                    return Ok(PreviewData {
                                        path: file_path,
                                        total_size,
                                        duration_ms,
                                        content: PreviewContent::Image {
                                            width: w as usize,
                                            height: h as usize,
                                            rgba: rgba_img.into_raw(),
                                        },
                                    });
                                }
                            }

                            let has_nul = bytes.iter().take(4096).any(|&b| b == 0);
                            if has_nul {
                                return Ok(PreviewData {
                                    path: file_path,
                                    total_size,
                                    duration_ms,
                                    content: PreviewContent::Binary,
                                });
                            }

                            Ok(PreviewData {
                                path: file_path,
                                total_size,
                                duration_ms,
                                content: PreviewContent::Text {
                                    text: String::from_utf8_lossy(&bytes).to_string(),
                                    truncated,
                                },
                            })
                        })();

                        let _ = res_tx_main.send(WorkResponse::PreviewLoaded { result: res });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::OpenFile {
                        repo_id,
                        snapshot_id,
                        file_path,
                    } => {
                        let res = (|| -> Result<(PathBuf, u64, f64), String> {
                            let repo = get_or_open_repo(&mut repo_cache, &creds, &repo_id, false)?;
                            let (path, size, dur) = repo
                                .extract_file_ephemeral(&snapshot_id, &file_path)
                                .map_err(|e| e.to_string())?;
                            crate::platform::open_file_in_os(&path).map_err(|e| e.to_string())?;
                            Ok((path, size, dur.as_secs_f64() * 1000.0))
                        })();
                        let _ = res_tx_main.send(WorkResponse::FileOpened { result: res });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::Restore {
                        repo_id,
                        snapshot_id,
                        subpath,
                        destination,
                    } => {
                        let res = get_or_open_repo(&mut repo_cache, &creds, &repo_id, false).and_then(|r| {
                            r.restore(&snapshot_id, subpath.as_deref(), &destination)
                                .map_err(|e| e.to_string())
                        });
                        let _ = res_tx_main.send(WorkResponse::RestoreFinished { result: res });
                        ctx_main.request_repaint();
                    }
                    WorkRequest::LoadRunLogs { run_id } => {
                        let res = open_default_store()
                            .and_then(|s| s.list_logs(&run_id))
                            .map_err(|e| e.to_string());
                        let _ = res_tx_main.send(WorkResponse::RunLogsLoaded {
                            run_id,
                            result: res,
                        });
                        ctx_main.request_repaint();
                    }
                }
            }
        });

        // 2. Automatic background scheduler thread (checks every 30s, catches up missed runs once)
        let sched_tx = req_tx.clone();
        std::thread::spawn(move || {
            std::thread::sleep(Duration::from_secs(15));
            loop {
                if let Ok(store) = open_default_store() {
                    if let Ok(tasks) = store.list_tasks() {
                        let tz = TimeZone::system();
                        for task in tasks.into_iter().filter(|t| t.enabled) {
                            let now = Timestamp::now();
                            let last_run = store
                                .list_runs(Some(&task.id), 1)
                                .ok()
                                .and_then(|r| r.into_iter().next())
                                .and_then(|r| r.started_at.parse::<Timestamp>().ok());
                            let created = task.created_at.parse::<Timestamp>().unwrap_or(now);
                            if scheduler::is_due(&task.schedule, last_run, created, now, &tz) {
                                let _ = sched_tx.send(WorkRequest::RunTask {
                                    task_id: task.id,
                                    scheduled: true,
                                });
                            }
                        }
                    }
                }
                std::thread::sleep(Duration::from_secs(30));
            }
        });

        Self {
            tx: req_tx,
            rx: res_rx,
        }
    }
}
