use std::path::{Path, PathBuf};

use anyhow::{Context, Result, anyhow};
use jiff::Timestamp;
use uuid::Uuid;

use crate::credentials::{CredentialStore, generate_recovery_key};
use crate::engine::AoniEngine;
use crate::hooks::{HookContext, HookStatus, run_hook};
use crate::models::{DestinationRunResult, RepositoryConfig, RunStatus, TaskConfig, TaskRunRecord};
use crate::preflight::check_destination;
use crate::retention::plan_retention;
use crate::store::Store;

/// Register (and optionally initialize) a destination repository, storing its encryption
/// key transparently in `creds` and saving metadata in `store`.
///
/// Returns `(RepositoryConfig, recovery_key)` so the UI/CLI can prompt the user to save
/// their Recovery Key once on creation.
pub fn register_repository(
    store: &Store,
    creds: &dyn CredentialStore,
    name: impl Into<String>,
    path: impl Into<String>,
    zstd_level: i32,
    min_free_bytes: Option<u64>,
    cache_dir: Option<String>,
    existing_recovery_key: Option<String>,
) -> Result<(RepositoryConfig, String)> {
    let name = name.into();
    let path = path.into();

    let preflight = check_destination(&path, min_free_bytes, false)?;
    let repo_id = Uuid::new_v4().to_string();
    let key = existing_recovery_key.unwrap_or_else(generate_recovery_key);

    let mut engine = AoniEngine::new(&path, &key);
    if let Some(ref cdir) = cache_dir {
        engine = engine.with_cache_dir(PathBuf::from(cdir));
    }

    if !preflight.repo_initialized {
        engine
            .init(Some(zstd_level))
            .with_context(|| format!("failed to initialize new repository at '{path}'"))?;
    } else {
        // Verify credentials work against the existing repository.
        engine
            .list_snapshots()
            .with_context(|| format!("failed to unlock existing repository at '{path}'"))?;
    }

    creds.set_repo_key(&repo_id, &key)?;

    let cfg = RepositoryConfig {
        id: repo_id,
        name,
        path,
        zstd_level,
        min_free_bytes,
        cache_dir,
        created_at: Timestamp::now().to_string(),
    };
    store.upsert_repository(&cfg)?;

    Ok((cfg, key))
}

/// Build an `AoniEngine` instance for a stored repository using credentials from `creds`.
pub fn open_engine_for_repo(
    repo: &RepositoryConfig,
    creds: &dyn CredentialStore,
) -> Result<AoniEngine> {
    let key = creds.get_repo_key(&repo.id)?;
    let mut engine = AoniEngine::new(&repo.path, key);
    if let Some(ref cdir) = repo.cache_dir {
        engine = engine.with_cache_dir(PathBuf::from(cdir));
    }
    Ok(engine)
}

/// Execute a configured task end-to-end across all of its destinations:
///
/// 1. Run pre-backup hooks (exit code `2` marks run as `partial`; fatal error cancels if configured).
/// 2. For each destination repository independently:
///    - Run destination preflight (reachable + writable + already initialized + free space).
///    - Run deduplicated zstd backup tagged with `task:<task_id>` (and `partial` if applicable).
///    - If clean and `auto_prune` is enabled, apply smart daily + distinct-monthly retention & prune.
/// 3. Run post-backup hooks with final status context.
/// 4. Persist full run summary and logs in SQLite.
pub fn run_task(
    store: &Store,
    creds: &dyn CredentialStore,
    task_id_or_name: &str,
) -> Result<TaskRunRecord> {
    let task: TaskConfig = store
        .get_task(task_id_or_name)?
        .ok_or_else(|| anyhow!("task '{task_id_or_name}' not found"))?;

    // Keep the PC awake for the whole run (released automatically on return).
    let _keep_awake = crate::power::KeepAwake::new();

    let run_id = Uuid::new_v4().to_string();
    let started_at = Timestamp::now().to_string();

    let mut run = TaskRunRecord {
        id: run_id.clone(),
        task_id: task.id.clone(),
        task_name: task.name.clone(),
        started_at,
        finished_at: None,
        status: RunStatus::Running,
        destination_results: Vec::new(),
        summary: None,
    };
    store.create_run(&run)?;
    store.append_log(
        &run_id,
        "INFO",
        &format!(
            "Starting task '{}' ({} source(s), {} destination(s))",
            task.name,
            task.sources.len(),
            task.repository_ids.len()
        ),
    )?;

    let mut hook_ctx = HookContext {
        task_id: task.id.clone(),
        task_name: task.name.clone(),
        run_id: run_id.clone(),
        status: "running".to_string(),
    };

    // ---- 1. Pre-backup hooks ----
    let mut is_partial = false;
    for hook in &task.pre_hooks {
        store.append_log(
            &run_id,
            "INFO",
            &format!("Running pre-backup hook: {}", hook.command),
        )?;
        match run_hook(hook, &hook_ctx) {
            Ok(outcome) => match outcome.status {
                HookStatus::Ok => {
                    store.append_log(
                        &run_id,
                        "INFO",
                        &format!(
                            "Pre-hook '{}' succeeded in {} ms",
                            hook.command, outcome.duration_ms
                        ),
                    )?;
                }
                HookStatus::Partial => {
                    is_partial = true;
                    store.append_log(
                        &run_id,
                        "WARN",
                        &format!(
                            "Pre-hook '{}' returned partial exit code {:?}; continuing without retention rotation",
                            hook.command, outcome.exit_code
                        ),
                    )?;
                }
                HookStatus::Failed | HookStatus::TimedOut => {
                    let msg = format!(
                        "Pre-hook '{}' failed ({:?}, exit {:?}): {}",
                        hook.command, outcome.status, outcome.exit_code, outcome.stderr
                    );
                    store.append_log(&run_id, "ERROR", &msg)?;
                    if hook.cancel_on_error {
                        run.status = RunStatus::Failed;
                        run.finished_at = Some(Timestamp::now().to_string());
                        run.summary = Some(msg);
                        store.update_run(&run)?;
                        return Ok(run);
                    }
                    is_partial = true;
                }
            },
            Err(e) => {
                let msg = format!("Failed to spawn pre-hook '{}': {e}", hook.command);
                store.append_log(&run_id, "ERROR", &msg)?;
                if hook.cancel_on_error {
                    run.status = RunStatus::Failed;
                    run.finished_at = Some(Timestamp::now().to_string());
                    run.summary = Some(msg);
                    store.update_run(&run)?;
                    return Ok(run);
                }
                is_partial = true;
            }
        }
    }

    // ---- 2. Validate sources ----
    let source_paths: Vec<PathBuf> = task.sources.iter().map(PathBuf::from).collect();
    let existing_sources: Vec<PathBuf> = source_paths
        .iter()
        .filter(|p| Path::new(p).exists())
        .cloned()
        .collect();
    if existing_sources.is_empty() {
        let msg = "None of the configured source paths exist or are accessible".to_string();
        store.append_log(&run_id, "ERROR", &msg)?;
        run.status = RunStatus::Failed;
        run.finished_at = Some(Timestamp::now().to_string());
        run.summary = Some(msg);
        store.update_run(&run)?;
        return Ok(run);
    }
    if existing_sources.len() < source_paths.len() {
        is_partial = true;
        store.append_log(
            &run_id,
            "WARN",
            "Some configured source paths were missing; marking run as partial",
        )?;
    }

    // ---- 3. Multi-destination execution ----
    let task_tag = format!("task:{}", task.id);
    let mut tags = vec![task_tag.clone()];
    if is_partial {
        tags.push("partial".to_string());
    }

    let mut succeeded_dests = 0usize;
    let mut failed_dests = 0usize;

    for repo_id in &task.repository_ids {
        let Some(repo_cfg) = store.get_repository(repo_id)? else {
            failed_dests += 1;
            let msg = format!("Configured destination repository '{repo_id}' not found in database");
            store.append_log(&run_id, "ERROR", &msg)?;
            run.destination_results.push(DestinationRunResult {
                repository_id: repo_id.clone(),
                repository_name: "<missing>".into(),
                repository_path: String::new(),
                status: RunStatus::Failed,
                snapshot_id: None,
                tree_id: None,
                files_new: 0,
                files_changed: 0,
                files_unmodified: 0,
                total_files: 0,
                total_bytes: 0,
                data_added_packed_bytes: 0,
                duration_ms: 0,
                pruned_snapshots: 0,
                error_message: Some(msg),
            });
            continue;
        };

        store.append_log(
            &run_id,
            "INFO",
            &format!(
                "Checking destination '{}' ({})",
                repo_cfg.name, repo_cfg.path
            ),
        )?;

        if let Err(e) = check_destination(&repo_cfg.path, repo_cfg.min_free_bytes, true) {
            failed_dests += 1;
            let msg = format!("Preflight failed for '{}': {e}", repo_cfg.name);
            store.append_log(&run_id, "ERROR", &msg)?;
            run.destination_results.push(DestinationRunResult {
                repository_id: repo_cfg.id.clone(),
                repository_name: repo_cfg.name.clone(),
                repository_path: repo_cfg.path.clone(),
                status: RunStatus::Failed,
                snapshot_id: None,
                tree_id: None,
                files_new: 0,
                files_changed: 0,
                files_unmodified: 0,
                total_files: 0,
                total_bytes: 0,
                data_added_packed_bytes: 0,
                duration_ms: 0,
                pruned_snapshots: 0,
                error_message: Some(msg),
            });
            continue;
        }

        let engine = match open_engine_for_repo(&repo_cfg, creds) {
            Ok(e) => e,
            Err(e) => {
                failed_dests += 1;
                let msg = format!("Failed to load credentials for '{}': {e}", repo_cfg.name);
                store.append_log(&run_id, "ERROR", &msg)?;
                run.destination_results.push(DestinationRunResult {
                    repository_id: repo_cfg.id.clone(),
                    repository_name: repo_cfg.name.clone(),
                    repository_path: repo_cfg.path.clone(),
                    status: RunStatus::Failed,
                    snapshot_id: None,
                    tree_id: None,
                    files_new: 0,
                    files_changed: 0,
                    files_unmodified: 0,
                    total_files: 0,
                    total_bytes: 0,
                    data_added_packed_bytes: 0,
                    duration_ms: 0,
                    pruned_snapshots: 0,
                    error_message: Some(msg),
                });
                continue;
            }
        };

        match engine.backup(&existing_sources, &tags, &task.excludes, Some(&task.name)) {
            Ok(report) => {
                succeeded_dests += 1;
                let dest_status = if is_partial {
                    RunStatus::Partial
                } else {
                    RunStatus::Success
                };

                store.append_log(
                    &run_id,
                    "INFO",
                    &format!(
                        "Destination '{}' backed up snapshot {} in {} ms (new={}, changed={}, unmodified={}, packed={})",
                        repo_cfg.name,
                        &report.snapshot_id[..8.min(report.snapshot_id.len())],
                        report.duration_ms,
                        report.files_new,
                        report.files_changed,
                        report.files_unmodified,
                        report.data_added_packed_bytes
                    ),
                )?;

                // Apply smart retention & prune ONLY if this destination run was completely clean.
                let mut pruned_snapshots = 0usize;
                if dest_status == RunStatus::Success && task.retention.auto_prune {
                    match engine.list_retention_candidates(&task_tag) {
                        Ok(candidates) => {
                            let plan = plan_retention(
                                &candidates,
                                &task.retention,
                                Timestamp::now(),
                                true,
                            );
                            if !plan.delete_ids.is_empty() {
                                match engine.delete_snapshots_and_prune(&plan.delete_ids) {
                                    Ok(n) => {
                                        pruned_snapshots = n;
                                        store.append_log(
                                            &run_id,
                                            "INFO",
                                            &format!(
                                                "Destination '{}': pruned {} expired snapshot(s) (kept {} distinct monthly, {} in daily window)",
                                                repo_cfg.name,
                                                n,
                                                plan.monthly_distinct_ids.len(),
                                                plan.daily_window_ids.len()
                                            ),
                                        )?;
                                    }
                                    Err(e) => {
                                        store.append_log(
                                            &run_id,
                                            "WARN",
                                            &format!(
                                                "Destination '{}': backup succeeded, but prune failed: {e}",
                                                repo_cfg.name
                                            ),
                                        )?;
                                    }
                                }
                            }
                        }
                        Err(e) => {
                            store.append_log(
                                &run_id,
                                "WARN",
                                &format!(
                                    "Destination '{}': skipped retention planning: {e}",
                                    repo_cfg.name
                                ),
                            )?;
                        }
                    }
                }

                run.destination_results.push(DestinationRunResult {
                    repository_id: repo_cfg.id.clone(),
                    repository_name: repo_cfg.name.clone(),
                    repository_path: repo_cfg.path.clone(),
                    status: dest_status,
                    snapshot_id: Some(report.snapshot_id),
                    tree_id: Some(report.tree_id),
                    files_new: report.files_new,
                    files_changed: report.files_changed,
                    files_unmodified: report.files_unmodified,
                    total_files: report.total_files_processed,
                    total_bytes: report.total_bytes_processed,
                    data_added_packed_bytes: report.data_added_packed_bytes,
                    duration_ms: report.duration_ms,
                    pruned_snapshots,
                    error_message: None,
                });
            }
            Err(e) => {
                failed_dests += 1;
                let msg = format!("Backup failed for destination '{}': {e}", repo_cfg.name);
                store.append_log(&run_id, "ERROR", &msg)?;
                run.destination_results.push(DestinationRunResult {
                    repository_id: repo_cfg.id.clone(),
                    repository_name: repo_cfg.name.clone(),
                    repository_path: repo_cfg.path.clone(),
                    status: RunStatus::Failed,
                    snapshot_id: None,
                    tree_id: None,
                    files_new: 0,
                    files_changed: 0,
                    files_unmodified: 0,
                    total_files: 0,
                    total_bytes: 0,
                    data_added_packed_bytes: 0,
                    duration_ms: 0,
                    pruned_snapshots: 0,
                    error_message: Some(msg),
                });
            }
        }
    }

    // ---- 4. Determine overall run status ----
    run.status = if succeeded_dests == 0 {
        RunStatus::Failed
    } else if failed_dests > 0 || is_partial {
        RunStatus::Partial
    } else {
        RunStatus::Success
    };

    hook_ctx.status = run.status.as_str().to_string();

    // ---- 5. Post-backup hooks ----
    for hook in &task.post_hooks {
        if hook.skip_on_error && run.status == RunStatus::Failed {
            store.append_log(
                &run_id,
                "INFO",
                &format!("Skipping post-hook '{}' due to failed run", hook.command),
            )?;
            continue;
        }
        match run_hook(hook, &hook_ctx) {
            Ok(outcome) => {
                let lvl = match outcome.status {
                    HookStatus::Ok => "INFO",
                    HookStatus::Partial => "WARN",
                    _ => "ERROR",
                };
                store.append_log(
                    &run_id,
                    lvl,
                    &format!(
                        "Post-hook '{}' finished ({:?}, exit {:?}) in {} ms",
                        hook.command, outcome.status, outcome.exit_code, outcome.duration_ms
                    ),
                )?;
            }
            Err(e) => {
                store.append_log(
                    &run_id,
                    "ERROR",
                    &format!("Failed to launch post-hook '{}': {e}", hook.command),
                )?;
            }
        }
    }

    run.finished_at = Some(Timestamp::now().to_string());
    run.summary = Some(format!(
        "{succeeded_dests}/{} destination(s) succeeded (status={})",
        task.repository_ids.len(),
        run.status.as_str()
    ));
    store.update_run(&run)?;

    Ok(run)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::credentials::MemoryCredentialStore;
    use crate::models::{HookConfig, RetentionPolicy, ScheduleConfig};

    #[test]
    fn multi_destination_backup_partial_hook_and_fault_isolation() {
        let tmp = tempfile::tempdir().unwrap();
        let src_dir = tmp.path().join("src");
        let repo_a_dir = tmp.path().join("repo-a");
        let repo_b_dir = tmp.path().join("repo-b");
        std::fs::create_dir_all(&src_dir).unwrap();
        std::fs::write(src_dir.join("hello.txt"), b"Hello AoniBackup!").unwrap();
        std::fs::write(src_dir.join("skip.tmp"), b"temp file to exclude").unwrap();

        let store = Store::open_in_memory().unwrap();
        let creds = MemoryCredentialStore::new();

        let (repo_a, key_a) = register_repository(
            &store,
            &creds,
            "DestA",
            repo_a_dir.to_str().unwrap(),
            3,
            Some(1024),
            None,
            None,
        )
        .unwrap();
        assert!(key_a.starts_with("AONI-"));

        let (repo_b, _key_b) = register_repository(
            &store,
            &creds,
            "DestB",
            repo_b_dir.to_str().unwrap(),
            3,
            Some(1024),
            None,
            None,
        )
        .unwrap();

        let now = Timestamp::now().to_string();
        let task = TaskConfig {
            id: "task-demo".into(),
            name: "DemoTask".into(),
            enabled: true,
            sources: vec![src_dir.to_str().unwrap().to_string()],
            excludes: vec!["*.tmp".into()],
            follow_symlinks: false,
            use_vss: false,
            repository_ids: vec![repo_a.id.clone(), repo_b.id.clone()],
            schedule: ScheduleConfig::Manual,
            retention: RetentionPolicy::default(),
            pre_hooks: vec![],
            post_hooks: vec![],
            created_at: now.clone(),
            updated_at: now,
        };
        store.upsert_task(&task).unwrap();

        // 1. Clean run to both destinations
        let run1 = run_task(&store, &creds, "DemoTask").unwrap();
        assert_eq!(run1.status, RunStatus::Success);
        assert_eq!(run1.destination_results.len(), 2);
        assert!(run1.destination_results.iter().all(|d| d.status == RunStatus::Success));

        // Verify streaming read + ephemeral single-file extraction + exclusion worked
        let eng_a = open_engine_for_repo(&repo_a, &creds).unwrap();
        let snap_id = run1.destination_results[0].snapshot_id.as_ref().unwrap();
        let files = eng_a.list_files(snap_id, None, true).unwrap();
        assert!(files.iter().any(|f| f.path.ends_with("hello.txt")));
        assert!(!files.iter().any(|f| f.path.ends_with("skip.tmp")));

        let hello_entry = files.iter().find(|f| f.path.ends_with("hello.txt")).unwrap();
        let (ephemeral_path, size, _) = eng_a.extract_file_ephemeral(snap_id, &hello_entry.path).unwrap();
        assert_eq!(size, 17);
        assert_eq!(std::fs::read(&ephemeral_path).unwrap(), b"Hello AoniBackup!");
        // Clean up ephemeral read-only file
        let mut perms = std::fs::metadata(&ephemeral_path).unwrap().permissions();
        perms.set_readonly(false);
        let _ = std::fs::set_permissions(&ephemeral_path, perms);
        let _ = std::fs::remove_file(&ephemeral_path);

        // 2. Simulate DestB going offline (deleted/unmounted): DestA must STILL succeed!
        std::fs::remove_dir_all(&repo_b_dir).unwrap();
        let run2 = run_task(&store, &creds, "DemoTask").unwrap();
        assert_eq!(run2.status, RunStatus::Partial);
        assert_eq!(run2.destination_results[0].status, RunStatus::Success);
        assert_eq!(run2.destination_results[1].status, RunStatus::Failed);
        // Must NOT auto-recreate missing repo_b_dir
        assert!(!repo_b_dir.exists());

        // 3. Verify pre-hook exit code 2 marks run as Partial and tags snapshot `partial`
        let mut partial_task = task.clone();
        partial_task.repository_ids = vec![repo_a.id.clone()];
        #[cfg(windows)]
        let partial_hook = HookConfig {
            command: "cmd.exe".into(),
            args: vec!["/C".into(), "exit /B 2".into()],
            timeout_secs: 10,
            partial_exit_codes: vec![2],
            cancel_on_error: true,
            skip_on_error: true,
        };
        #[cfg(not(windows))]
        let partial_hook = HookConfig {
            command: "sh".into(),
            args: vec!["-c".into(), "exit 2".into()],
            timeout_secs: 10,
            partial_exit_codes: vec![2],
            cancel_on_error: true,
            skip_on_error: true,
        };
        partial_task.pre_hooks = vec![partial_hook];
        store.upsert_task(&partial_task).unwrap();

        let run3 = run_task(&store, &creds, "DemoTask").unwrap();
        assert_eq!(run3.status, RunStatus::Partial);
        let cands = eng_a.list_retention_candidates("task:task-demo").unwrap();
        assert!(cands.iter().any(|c| c.is_partial));

        // 4. Verify repository integrity check passes
        let check = eng_a.check(true).unwrap();
        assert!(check.ok);
    }
}
