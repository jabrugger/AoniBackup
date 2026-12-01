use std::path::PathBuf;

use anyhow::{Result, anyhow};
use aoni_core::{
    AoniEngine, OsCredentialStore, RetentionPolicy, ScheduleConfig, Store, TaskConfig,
    open_engine_for_repo, register_repository, run_task,
};
use clap::{Parser, Subcommand};

#[derive(Parser)]
#[command(name = "aoni", version, about = "AoniBackup CLI — Fast, deduplicated, MIT-licensed backup engine")]
struct Cli {
    /// Custom SQLite database path (default: %LOCALAPPDATA%\AoniBackup\aoni.db)
    #[arg(long)]
    db: Option<PathBuf>,

    /// Direct mode repository path (bypasses SQLite store; or set AONI_REPO)
    #[arg(short, long)]
    repo: Option<String>,

    /// Direct mode repository password (or set AONI_PASSWORD)
    #[arg(short, long)]
    password: Option<String>,

    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Manage configured destination repositories (SQLite + Windows Credential Manager)
    Repo {
        #[command(subcommand)]
        action: RepoAction,
    },
    /// Manage and execute backup tasks (multi-destination, hooks, smart retention)
    Task {
        #[command(subcommand)]
        action: TaskAction,
    },
    /// Inspect task execution history and logs
    Runs {
        #[command(subcommand)]
        action: RunsAction,
    },
    /// Export configuration bundle (repositories + tasks, zero secrets) with SHA-256
    ExportConfig {
        /// Optional output JSON file path (prints to stdout if omitted)
        #[arg(short, long)]
        out: Option<PathBuf>,
    },
    /// Direct mode: initialize a standalone encrypted zstd repository
    Init {
        #[arg(long, default_value_t = 3)]
        zstd_level: i32,
    },
    /// Direct mode: run a standalone backup
    Backup {
        #[arg(required = true)]
        sources: Vec<PathBuf>,
        #[arg(long)]
        tag: Vec<String>,
        #[arg(long)]
        exclude: Vec<String>,
        #[arg(long)]
        label: Option<String>,
    },
    /// List snapshots in a repository (managed repo name/id or direct --repo)
    Snapshots {
        /// Managed repository name or ID (omit when using --repo/--password)
        repo_name: Option<String>,
    },
    /// Browse files inside a snapshot
    Ls {
        /// Snapshot ID (or "latest")
        snapshot: String,
        /// Managed repository name or ID (omit when using --repo/--password)
        #[arg(long)]
        repo_name: Option<String>,
        #[arg(long)]
        path: Option<String>,
        #[arg(short, long, default_value_t = false)]
        recursive: bool,
    },
    /// Stream bytes from a file inside a snapshot without extracting to disk
    Preview {
        snapshot: String,
        file: String,
        #[arg(long)]
        repo_name: Option<String>,
        #[arg(long, default_value_t = 4096)]
        max_bytes: usize,
    },
    /// Restore a snapshot or subpath to a destination directory
    Restore {
        snapshot: String,
        #[arg(short, long)]
        dest: PathBuf,
        #[arg(long)]
        repo_name: Option<String>,
        #[arg(long)]
        path: Option<String>,
    },
    /// Run Phase 0 benchmark: init + full backup + incremental backup + streaming read
    Bench {
        source: PathBuf,
        #[arg(long, default_value_t = 3)]
        zstd_level: i32,
        #[arg(long)]
        exclude: Vec<String>,
    },
}

#[derive(Subcommand)]
enum RepoAction {
    /// Register (and initialize if new) a destination repository
    Add {
        /// Friendly name (e.g. "LocalE", "Server5", "pCloud")
        name: String,
        /// Destination path (local folder, mounted drive, or UNC/SMB share)
        path: String,
        #[arg(long, default_value_t = 3)]
        zstd_level: i32,
        /// Minimum required free space in MiB before running backups
        #[arg(long)]
        min_free_mib: Option<u64>,
        /// Optional cache directory (recommended for SMB/cloud destinations)
        #[arg(long)]
        cache_dir: Option<String>,
        /// Existing recovery key if attaching an already initialized repository
        #[arg(long)]
        recovery_key: Option<String>,
    },
    /// List all configured repositories
    List,
    /// Verify repository integrity
    Check {
        /// Repository name or ID
        name: String,
        /// Read and verify all encrypted data blobs (slower, full verification)
        #[arg(long, default_value_t = false)]
        read_data: bool,
    },
}

#[derive(Subcommand)]
enum TaskAction {
    /// Create or update a backup task
    Add {
        /// Task name (e.g. "Sistemas", "Clarion")
        name: String,
        /// One or more source paths
        #[arg(long = "source", required = true)]
        sources: Vec<String>,
        /// One or more destination repository names or IDs
        #[arg(long = "dest", required = true)]
        destinations: Vec<String>,
        /// Exclusion patterns (repeatable)
        #[arg(long = "exclude")]
        excludes: Vec<String>,
        /// Minimum daily retention window in days
        #[arg(long, default_value_t = 35)]
        daily_days: u32,
        /// Number of distinct monthly versions to keep
        #[arg(long, default_value_t = 6)]
        monthly_keep: u32,
    },
    /// List all configured tasks
    List,
    /// Execute a task now across all of its destinations
    Run {
        /// Task name or ID
        name: String,
    },
}

#[derive(Subcommand)]
enum RunsAction {
    /// List recent task executions
    List {
        #[arg(long)]
        task: Option<String>,
        #[arg(long, default_value_t = 20)]
        limit: usize,
    },
    /// Print logs for a specific run ID
    Logs { run_id: String },
}

fn format_bytes(bytes: u64) -> String {
    const UNITS: [&str; 5] = ["B", "KiB", "MiB", "GiB", "TiB"];
    let mut val = bytes as f64;
    let mut idx = 0;
    while val >= 1024.0 && idx < UNITS.len() - 1 {
        val /= 1024.0;
        idx += 1;
    }
    format!("{val:.2} {}", UNITS[idx])
}

fn open_store(db: Option<&PathBuf>) -> Result<Store> {
    let path = match db {
        Some(p) => p.clone(),
        None => Store::default_db_path()?,
    };
    Store::open(&path)
}

fn resolve_engine(
    cli: &Cli,
    managed_repo_name: Option<&str>,
) -> Result<AoniEngine> {
    if let Some(name) = managed_repo_name {
        let store = open_store(cli.db.as_ref())?;
        let creds = OsCredentialStore::new();
        let repo = store
            .get_repository(name)?
            .ok_or_else(|| anyhow!("repository '{name}' not found"))?;
        return open_engine_for_repo(&repo, &creds);
    }

    let repo = cli
        .repo
        .clone()
        .or_else(|| std::env::var("AONI_REPO").ok())
        .ok_or_else(|| anyhow!("missing --repo (or --repo-name for a managed repository)"))?;
    let password = cli
        .password
        .clone()
        .or_else(|| std::env::var("AONI_PASSWORD").ok())
        .ok_or_else(|| anyhow!("missing --password (or AONI_PASSWORD env var)"))?;
    Ok(AoniEngine::new(repo, password))
}

fn main() -> Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new("warn")),
        )
        .init();

    let cli = Cli::parse();

    match &cli.command {
        Commands::Repo { action } => {
            let store = open_store(cli.db.as_ref())?;
            let creds = OsCredentialStore::new();
            match action {
                RepoAction::Add {
                    name,
                    path,
                    zstd_level,
                    min_free_mib,
                    cache_dir,
                    recovery_key,
                } => {
                    let min_free_bytes = min_free_mib.map(|m| m * 1024 * 1024);
                    let (cfg, key) = register_repository(
                        &store,
                        &creds,
                        name.clone(),
                        path.clone(),
                        *zstd_level,
                        min_free_bytes,
                        cache_dir.clone(),
                        recovery_key.clone(),
                    )?;
                    println!("Repository '{}' registered (id: {}).", cfg.name, cfg.id);
                    println!("IMPORTANT — Save this Recovery Key in a safe place (stored in Windows Credential Manager):");
                    println!("  {key}");
                }
                RepoAction::List => {
                    let repos = store.list_repositories()?;
                    println!("{}", serde_json::to_string_pretty(&repos)?);
                }
                RepoAction::Check { name, read_data } => {
                    let repo = store
                        .get_repository(name)?
                        .ok_or_else(|| anyhow!("repository '{name}' not found"))?;
                    let engine = open_engine_for_repo(&repo, &creds)?;
                    let report = engine.check(*read_data)?;
                    println!("{}", serde_json::to_string_pretty(&report)?);
                }
            }
        }
        Commands::Task { action } => {
            let store = open_store(cli.db.as_ref())?;
            let creds = OsCredentialStore::new();
            match action {
                TaskAction::Add {
                    name,
                    sources,
                    destinations,
                    excludes,
                    daily_days,
                    monthly_keep,
                } => {
                    let mut repo_ids = Vec::new();
                    for d in destinations {
                        let r = store
                            .get_repository(d)?
                            .ok_or_else(|| anyhow!("destination repository '{d}' not found"))?;
                        repo_ids.push(r.id);
                    }
                    let now = jiff::Timestamp::now().to_string();
                    let existing = store.get_task(name)?;
                    let (id, created_at) = match existing {
                        Some(t) => (t.id, t.created_at),
                        None => (uuid::Uuid::new_v4().to_string(), now.clone()),
                    };
                    let task = TaskConfig {
                        id,
                        name: name.clone(),
                        enabled: true,
                        sources: sources.clone(),
                        excludes: excludes.clone(),
                        follow_symlinks: false,
                        use_vss: false,
                        repository_ids: repo_ids,
                        schedule: ScheduleConfig::Manual,
                        retention: RetentionPolicy {
                            daily_min_days: *daily_days,
                            monthly_distinct_keep: *monthly_keep,
                            auto_prune: true,
                        },
                        pre_hooks: vec![],
                        post_hooks: vec![],
                        created_at,
                        updated_at: now,
                    };
                    store.upsert_task(&task)?;
                    println!("{}", serde_json::to_string_pretty(&task)?);
                }
                TaskAction::List => {
                    let tasks = store.list_tasks()?;
                    println!("{}", serde_json::to_string_pretty(&tasks)?);
                }
                TaskAction::Run { name } => {
                    let run = run_task(&store, &creds, name)?;
                    println!("{}", serde_json::to_string_pretty(&run)?);
                }
            }
        }
        Commands::Runs { action } => {
            let store = open_store(cli.db.as_ref())?;
            match action {
                RunsAction::List { task, limit } => {
                    let task_id = match task {
                        Some(t) => store.get_task(t)?.map(|x| x.id),
                        None => None,
                    };
                    let runs = store.list_runs(task_id.as_deref(), *limit)?;
                    println!("{}", serde_json::to_string_pretty(&runs)?);
                }
                RunsAction::Logs { run_id } => {
                    let logs = store.list_logs(run_id)?;
                    for l in logs {
                        println!("[{}] {:5} {}", l.timestamp, l.level, l.message);
                    }
                }
            }
        }
        Commands::ExportConfig { out } => {
            let store = open_store(cli.db.as_ref())?;
            let bundle = store.export_config()?;
            let json = serde_json::to_string_pretty(&bundle)?;
            if let Some(path) = out {
                std::fs::write(path, &json)?;
                println!("Exported configuration to {} (sha256: {}).", path.display(), bundle.sha256);
            } else {
                println!("{json}");
            }
        }
        Commands::Init { zstd_level } => {
            let engine = resolve_engine(&cli, None)?;
            engine.init(Some(*zstd_level))?;
            println!("Repository initialized (zstd level {zstd_level}).");
        }
        Commands::Backup {
            sources,
            tag,
            exclude,
            label,
        } => {
            let engine = resolve_engine(&cli, None)?;
            let report = engine.backup(sources, tag, exclude, label.as_deref())?;
            println!("{}", serde_json::to_string_pretty(&report)?);
        }
        Commands::Snapshots { repo_name } => {
            let engine = resolve_engine(&cli, repo_name.as_deref())?;
            let snaps = engine.list_snapshots()?;
            println!("{}", serde_json::to_string_pretty(&snaps)?);
        }
        Commands::Ls {
            snapshot,
            repo_name,
            path,
            recursive,
        } => {
            let engine = resolve_engine(&cli, repo_name.as_deref())?;
            let entries = engine.list_files(snapshot, path.as_deref(), *recursive)?;
            for e in entries {
                let kind = if e.is_dir { "DIR " } else { "FILE" };
                println!("{kind} {:>12}  {}", format_bytes(e.size), e.path);
            }
        }
        Commands::Preview {
            snapshot,
            file,
            repo_name,
            max_bytes,
        } => {
            let engine = resolve_engine(&cli, repo_name.as_deref())?;
            let (bytes, total, elapsed) =
                engine.read_file_bytes(snapshot, file, 0, *max_bytes)?;
            println!(
                "Read {} of {} in {:.2} ms (in-memory streaming, 0 disk writes):",
                format_bytes(bytes.len() as u64),
                format_bytes(total),
                elapsed.as_secs_f64() * 1000.0
            );
            println!("---");
            println!("{}", String::from_utf8_lossy(&bytes));
        }
        Commands::Restore {
            snapshot,
            dest,
            repo_name,
            path,
        } => {
            let engine = resolve_engine(&cli, repo_name.as_deref())?;
            let report = engine.restore(snapshot, path.as_deref(), dest)?;
            println!("{}", serde_json::to_string_pretty(&report)?);
        }
        Commands::Bench {
            source,
            zstd_level,
            exclude,
        } => {
            let engine = resolve_engine(&cli, None)?;
            println!("=== AoniBackup Phase 0 Benchmark ===");
            println!("Source: {} (read-only)", source.display());
            println!("Zstd level: {zstd_level}");

            engine.init(Some(*zstd_level))?;
            println!("\n[1/4] Running initial backup...");
            let r1 = engine.backup(
                std::slice::from_ref(source),
                &["bench".to_string()],
                exclude,
                Some("phase0-bench"),
            )?;
            let ratio = if r1.total_bytes_processed > 0 {
                (r1.repo_size_bytes as f64 / r1.total_bytes_processed as f64) * 100.0
            } else {
                0.0
            };
            let throughput_mb_s = if r1.duration_ms > 0 {
                (r1.total_bytes_processed as f64 / (1024.0 * 1024.0))
                    / (r1.duration_ms as f64 / 1000.0)
            } else {
                0.0
            };
            println!(
                "  Snapshot: {} (tree {})",
                &r1.snapshot_id[..8.min(r1.snapshot_id.len())],
                &r1.tree_id[..8.min(r1.tree_id.len())]
            );
            println!(
                "  Files: {} | Processed: {} | Repo on disk: {} ({ratio:.1}% of original)",
                r1.total_files_processed,
                format_bytes(r1.total_bytes_processed),
                format_bytes(r1.repo_size_bytes)
            );
            println!(
                "  Duration: {:.2} s ({throughput_mb_s:.1} MiB/s)",
                r1.duration_ms as f64 / 1000.0
            );

            println!("\n[2/4] Running 2nd (incremental/dedup) backup...");
            let r2 = engine.backup(
                std::slice::from_ref(source),
                &["bench".to_string()],
                exclude,
                Some("phase0-bench"),
            )?;
            println!(
                "  Snapshot: {} (tree {} | unchanged_tree={})",
                &r2.snapshot_id[..8.min(r2.snapshot_id.len())],
                &r2.tree_id[..8.min(r2.tree_id.len())],
                r1.tree_id == r2.tree_id
            );
            println!(
                "  New/Changed/Unmodified: {}/{}/{} | Data added packed: {} | Repo on disk: {}",
                r2.files_new,
                r2.files_changed,
                r2.files_unmodified,
                format_bytes(r2.data_added_packed_bytes),
                format_bytes(r2.repo_size_bytes)
            );
            println!("  Duration: {:.2} s", r2.duration_ms as f64 / 1000.0);

            println!("\n[3/4] Listing snapshot entries...");
            let ls_start = std::time::Instant::now();
            let entries = engine.list_files(&r2.snapshot_id, None, true)?;
            let first_file = entries.iter().find(|e| !e.is_dir && e.size > 0).cloned();
            println!(
                "  Listed {} entries in {:.2} ms",
                entries.len(),
                ls_start.elapsed().as_secs_f64() * 1000.0
            );

            println!("\n[4/4] In-memory streaming read of 1 file (0 disk writes)...");
            if let Some(f) = first_file {
                let (bytes, total, dur) =
                    engine.read_file_bytes(&r2.snapshot_id, &f.path, 0, 1024)?;
                println!(
                    "  File: {} ({}) -> read {} in {:.2} ms",
                    f.path,
                    format_bytes(total),
                    format_bytes(bytes.len() as u64),
                    dur.as_secs_f64() * 1000.0
                );
            } else {
                println!("  No non-empty files found to preview.");
            }
        }
    }

    Ok(())
}
