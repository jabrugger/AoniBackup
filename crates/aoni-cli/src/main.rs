use std::path::PathBuf;

use anyhow::Result;
use aoni_core::AoniEngine;
use clap::{Parser, Subcommand};

#[derive(Parser)]
#[command(name = "aoni", version, about = "AoniBackup CLI (Phase 0 / Core Engine)")]
struct Cli {
    /// Repository path (local folder, SMB/UNC, or mounted drive; or set AONI_REPO)
    #[arg(short, long)]
    repo: Option<String>,

    /// Repository password (or set AONI_PASSWORD)
    #[arg(short, long)]
    password: Option<String>,

    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Initialize a new encrypted deduplicated zstd repository
    Init {
        /// Zstd compression level (1..22, default 3)
        #[arg(long, default_value_t = 3)]
        zstd_level: i32,
    },
    /// Run a backup of one or more source paths
    Backup {
        /// Source paths to back up
        #[arg(required = true)]
        sources: Vec<PathBuf>,
        /// Optional tags (repeatable)
        #[arg(long)]
        tag: Vec<String>,
        /// Optional exclude glob patterns (repeatable)
        #[arg(long)]
        exclude: Vec<String>,
        /// Optional snapshot label
        #[arg(long)]
        label: Option<String>,
    },
    /// List snapshots in the repository
    Snapshots,
    /// Browse files inside a snapshot
    Ls {
        /// Snapshot ID (or "latest")
        snapshot: String,
        /// Optional subpath inside the snapshot
        #[arg(long)]
        path: Option<String>,
        /// List recursively
        #[arg(short, long, default_value_t = false)]
        recursive: bool,
    },
    /// Stream bytes from a file inside a snapshot without extracting to disk
    Preview {
        /// Snapshot ID (or "latest")
        snapshot: String,
        /// File path inside the snapshot
        file: String,
        /// Max bytes to read
        #[arg(long, default_value_t = 4096)]
        max_bytes: usize,
    },
    /// Restore a snapshot or subpath to a destination directory
    Restore {
        /// Snapshot ID (or "latest")
        snapshot: String,
        /// Destination directory
        #[arg(short, long)]
        dest: PathBuf,
        /// Optional subpath inside the snapshot
        #[arg(long)]
        path: Option<String>,
    },
    /// Phase 0 benchmark: init + full backup + incremental backup + streaming read
    Bench {
        /// Source folder to benchmark (read-only)
        source: PathBuf,
        /// Zstd compression level (default 3)
        #[arg(long, default_value_t = 3)]
        zstd_level: i32,
        /// Optional exclude globs
        #[arg(long)]
        exclude: Vec<String>,
    },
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

fn main() -> Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new("warn")),
        )
        .init();

    let cli = Cli::parse();
    let repo = cli
        .repo
        .or_else(|| std::env::var("AONI_REPO").ok())
        .ok_or_else(|| anyhow::anyhow!("missing --repo (or AONI_REPO env var)"))?;
    let password = cli
        .password
        .or_else(|| std::env::var("AONI_PASSWORD").ok())
        .ok_or_else(|| anyhow::anyhow!("missing --password (or AONI_PASSWORD env var)"))?;
    let engine = AoniEngine::new(repo, password);

    match cli.command {
        Commands::Init { zstd_level } => {
            engine.init(Some(zstd_level))?;
            println!("Repository initialized (zstd level {zstd_level}).");
        }
        Commands::Backup {
            sources,
            tag,
            exclude,
            label,
        } => {
            let report = engine.backup(&sources, &tag, &exclude, label.as_deref())?;
            println!("{}", serde_json::to_string_pretty(&report)?);
        }
        Commands::Snapshots => {
            let snaps = engine.list_snapshots()?;
            println!("{}", serde_json::to_string_pretty(&snaps)?);
        }
        Commands::Ls {
            snapshot,
            path,
            recursive,
        } => {
            let entries = engine.list_files(&snapshot, path.as_deref(), recursive)?;
            for e in entries {
                let kind = if e.is_dir { "DIR " } else { "FILE" };
                println!("{kind} {:>12}  {}", format_bytes(e.size), e.path);
            }
        }
        Commands::Preview {
            snapshot,
            file,
            max_bytes,
        } => {
            let (bytes, total, elapsed) =
                engine.read_file_bytes(&snapshot, &file, 0, max_bytes)?;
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
            path,
        } => {
            let report = engine.restore(&snapshot, path.as_deref(), &dest)?;
            println!("{}", serde_json::to_string_pretty(&report)?);
        }
        Commands::Bench {
            source,
            zstd_level,
            exclude,
        } => {
            println!("=== AoniBackup Phase 0 Benchmark ===");
            println!("Source: {} (read-only)", source.display());
            println!("Zstd level: {zstd_level}");

            engine.init(Some(zstd_level))?;
            println!("\n[1/4] Running initial backup...");
            let r1 = engine.backup(
                std::slice::from_ref(&source),
                &["bench".to_string()],
                &exclude,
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
                std::slice::from_ref(&source),
                &["bench".to_string()],
                &exclude,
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
