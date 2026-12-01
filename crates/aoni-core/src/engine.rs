use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use anyhow::{Context, Result};
use rustic_backend::BackendOptions;
use rustic_core::repofile::{NodeType, SnapshotFile, SnapshotId};
use rustic_core::{
    BackupOptions, CheckOptions, ConfigOptions, Credentials, IndexedFullStatus, KeyOptions,
    LocalDestination, LsOptions, PathList, PruneOptions, Repository, RepositoryOptions,
    RestoreOptions, SnapshotOptions,
};
use serde::Serialize;

use crate::retention::RetentionCandidate;

/// Summary of a completed backup run.
#[derive(Debug, Clone, Serialize)]
pub struct BackupReport {
    pub snapshot_id: String,
    pub tree_id: String,
    pub duration_ms: u128,
    pub files_new: u64,
    pub files_changed: u64,
    pub files_unmodified: u64,
    pub total_files_processed: u64,
    pub total_bytes_processed: u64,
    pub data_added_bytes: u64,
    pub data_added_packed_bytes: u64,
    pub repo_size_bytes: u64,
}

/// Lightweight snapshot metadata for UI/CLI listing.
#[derive(Debug, Clone, Serialize)]
pub struct SnapshotSummary {
    pub id: String,
    pub short_id: String,
    pub tree_id: String,
    pub time: String,
    pub hostname: String,
    pub paths: Vec<String>,
    pub tags: Vec<String>,
    pub total_files: Option<u64>,
    pub total_bytes: Option<u64>,
}

/// Entry returned when browsing a snapshot tree.
#[derive(Debug, Clone, Serialize)]
pub struct FileEntry {
    pub path: String,
    pub is_dir: bool,
    pub size: u64,
    pub mtime: Option<String>,
}

/// Summary of a restore operation.
#[derive(Debug, Clone, Serialize)]
pub struct RestoreReport {
    pub duration_ms: u128,
    pub destination: String,
}

/// Summary of a repository integrity check.
#[derive(Debug, Clone, Serialize)]
pub struct CheckReport {
    pub ok: bool,
    pub duration_ms: u128,
    pub read_data: bool,
    pub details: String,
}

/// Core wrapper around `rustic_core` for AoniBackup repositories.
pub struct AoniEngine {
    repo_path: String,
    password: String,
    cache_dir: Option<PathBuf>,
    no_cache: bool,
}

impl AoniEngine {
    pub fn new(repo_path: impl Into<String>, password: impl Into<String>) -> Self {
        let repo_path = repo_path.into();
        // Local drive paths (e.g. C:\..., D:\..., E:\...) do not benefit from duplicating
        // packs/indexes into a second local cache directory; remote/UNC/cloud paths do.
        let is_local_drive = !repo_path.starts_with("\\\\")
            && !repo_path.contains("://")
            && Path::new(&repo_path).is_absolute();
        Self {
            repo_path,
            password: password.into(),
            cache_dir: None,
            no_cache: is_local_drive,
        }
    }

    pub fn with_cache_dir(mut self, dir: PathBuf) -> Self {
        self.cache_dir = Some(dir);
        self.no_cache = false;
        self
    }

    pub fn with_no_cache(mut self, no_cache: bool) -> Self {
        self.no_cache = no_cache;
        self
    }

    fn repo_options(&self) -> RepositoryOptions {
        let mut opts = RepositoryOptions::default();
        opts.no_cache = self.no_cache;
        if let Some(ref dir) = self.cache_dir {
            opts.cache_dir = Some(dir.clone());
        }
        opts
    }

    fn backends(&self) -> Result<rustic_core::RepositoryBackends> {
        BackendOptions::default()
            .repository(&self.repo_path)
            .to_backends()
            .with_context(|| format!("failed to initialize backend for '{}'", self.repo_path))
    }

    fn credentials(&self) -> Credentials {
        Credentials::Password(self.password.clone())
    }

    /// Initialize a new encrypted, deduplicated zstd repository.
    pub fn init(&self, compression_level: Option<i32>) -> Result<()> {
        let backends = self.backends()?;
        let repo_opts = self.repo_options();
        let key_opts = KeyOptions::default();
        let mut config_opts = ConfigOptions::default();
        config_opts.set_compression = Some(compression_level.unwrap_or(3));

        Repository::new(&repo_opts, &backends)?
            .init(&self.credentials(), &key_opts, &config_opts)
            .context("failed to initialize repository")?;

        Ok(())
    }

    /// Open and index the repository once, returning a reusable in-memory handle for
    /// instant (~1-10 ms) snapshot browsing, in-memory previews, and single-file opens.
    pub fn open_cached(&self) -> Result<OpenedRepo> {
        let backends = self.backends()?;
        let repo_opts = self.repo_options();
        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())
            .context("failed to open repository")?
            .to_indexed()
            .context("failed to load repository index")?;
        Ok(OpenedRepo { repo })
    }

    /// Run a deduplicated backup of one or more paths into the repository.
    pub fn backup(
        &self,
        sources: &[PathBuf],
        tags: &[String],
        excludes: &[String],
        label: Option<&str>,
    ) -> Result<BackupReport> {
        let start = Instant::now();
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())
            .context("failed to open repository")?
            .to_indexed_ids()
            .context("failed to load repository index")?;

        let mut snap_opts = SnapshotOptions::default();
        if !tags.is_empty() {
            snap_opts = snap_opts
                .add_tags(&tags.join(","))
                .context("failed to parse snapshot tags")?;
        }
        if let Some(lbl) = label {
            snap_opts = snap_opts.label(lbl.to_string());
        }
        let snap_template = snap_opts.to_snapshot()?;

        let mut backup_opts = BackupOptions::default();
        if !excludes.is_empty() {
            backup_opts.excludes.globs = excludes.iter().map(|e| format!("!{e}")).collect();
        }

        let source_list = PathList::from_iter(sources.iter().cloned())
            .sanitize()
            .context("failed to sanitize source paths")?;

        let snap: SnapshotFile = repo
            .backup(&backup_opts, &source_list, snap_template)
            .context("backup execution failed")?;

        let duration = start.elapsed();
        let summary = snap.summary.as_ref();
        let repo_size_bytes = dir_size_bytes(Path::new(&self.repo_path)).unwrap_or(0);

        Ok(BackupReport {
            snapshot_id: snap.id.to_string(),
            tree_id: snap.tree.to_string(),
            duration_ms: duration.as_millis(),
            files_new: summary.map(|s| s.files_new).unwrap_or(0),
            files_changed: summary.map(|s| s.files_changed).unwrap_or(0),
            files_unmodified: summary.map(|s| s.files_unmodified).unwrap_or(0),
            total_files_processed: summary.map(|s| s.total_files_processed).unwrap_or(0),
            total_bytes_processed: summary.map(|s| s.total_bytes_processed).unwrap_or(0),
            data_added_bytes: summary.map(|s| s.data_added).unwrap_or(0),
            data_added_packed_bytes: summary.map(|s| s.data_added_packed).unwrap_or(0),
            repo_size_bytes,
        })
    }

    /// List all snapshots stored in the repository, newest first.
    pub fn list_snapshots(&self) -> Result<Vec<SnapshotSummary>> {
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())
            .context("failed to open repository")?;

        let mut snaps = repo
            .get_all_snapshots()
            .context("failed to load snapshots")?;
        snaps.sort_by(|a, b| b.time.cmp(&a.time));

        Ok(snaps
            .into_iter()
            .map(|s| {
                let id_str = s.id.to_string();
                let short_id = id_str.chars().take(8).collect();
                SnapshotSummary {
                    id: id_str,
                    short_id,
                    tree_id: s.tree.to_string(),
                    time: s.time.to_string(),
                    hostname: s.hostname,
                    paths: s.paths.iter().map(|p| p.to_string()).collect(),
                    tags: s.tags.iter().map(|t| t.to_string()).collect(),
                    total_files: s.summary.as_ref().map(|m| m.total_files_processed),
                    total_bytes: s.summary.as_ref().map(|m| m.total_bytes_processed),
                }
            })
            .collect())
    }

    /// Collect snapshots tagged with `required_tag` as retention candidates.
    pub fn list_retention_candidates(&self, required_tag: &str) -> Result<Vec<RetentionCandidate>> {
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())
            .context("failed to open repository")?;

        let snaps = repo.get_all_snapshots()?;
        let mut out = Vec::new();
        for s in snaps {
            let has_tag = s.tags.iter().any(|t| t == required_tag);
            if !has_tag {
                continue;
            }
            let is_partial = s.tags.iter().any(|t| t == "partial");
            let is_parked = s.tags.iter().any(|t| t == "parked");
            let year_month = format!("{:04}-{:02}", s.time.year(), s.time.month());
            out.push(RetentionCandidate {
                id: s.id.to_string(),
                tree_id: s.tree.to_string(),
                timestamp: s.time.timestamp(),
                year_month,
                is_partial,
                is_parked,
            });
        }
        Ok(out)
    }

    /// Delete the given snapshot IDs and run lock-free prune to reclaim unreferenced packs.
    pub fn delete_snapshots_and_prune(&self, snapshot_ids: &[String]) -> Result<usize> {
        if snapshot_ids.is_empty() {
            return Ok(0);
        }
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())
            .context("failed to open repository")?;

        let mut parsed_ids: Vec<SnapshotId> = Vec::with_capacity(snapshot_ids.len());
        for raw in snapshot_ids {
            let id: SnapshotId = raw
                .parse()
                .with_context(|| format!("invalid snapshot id '{raw}'"))?;
            parsed_ids.push(id);
        }

        let deleted_count = parsed_ids.len();
        repo.delete_snapshots(&parsed_ids)
            .context("failed to delete expired snapshots")?;

        let prune_opts = PruneOptions::default();
        let plan = repo
            .prune_plan(&prune_opts)
            .context("failed to compute prune plan")?;
        repo.prune(&prune_opts, plan)
            .context("failed to execute repository prune")?;

        Ok(deleted_count)
    }

    /// Verify repository structure, index consistency, and optionally read all data blobs.
    pub fn check(&self, read_data: bool) -> Result<CheckReport> {
        let start = Instant::now();
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())
            .context("failed to open repository")?;

        let mut opts = CheckOptions::default();
        opts.read_data = read_data;
        let results = repo.check(opts).context("repository check failed")?;
        let ok = results.is_ok().is_ok();

        Ok(CheckReport {
            ok,
            duration_ms: start.elapsed().as_millis(),
            read_data,
            details: format!("{results:?}"),
        })
    }

    /// List entries inside a snapshot (optionally scoped to a subpath).
    pub fn list_files(
        &self,
        snapshot_id: &str,
        subpath: Option<&str>,
        recursive: bool,
    ) -> Result<Vec<FileEntry>> {
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())?
            .to_indexed()?;

        let spec = match subpath {
            Some(p) if !p.is_empty() => format!("{snapshot_id}:{p}"),
            _ => snapshot_id.to_string(),
        };
        let node = repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate '{spec}'"))?;

        let mut ls_opts = LsOptions::default();
        ls_opts.recursive = recursive;

        let mut entries = Vec::new();
        for item in repo.ls(&node, &ls_opts)? {
            let (path, n) = item?;
            entries.push(FileEntry {
                path: path.to_string_lossy().to_string(),
                is_dir: matches!(n.node_type, NodeType::Dir),
                size: n.meta.size,
                mtime: n.meta.mtime.map(|t| t.to_string()),
            });
        }
        Ok(entries)
    }

    /// Read bytes directly from a file inside a snapshot into memory without extracting to disk.
    pub fn read_file_bytes(
        &self,
        snapshot_id: &str,
        file_path: &str,
        offset: usize,
        max_bytes: usize,
    ) -> Result<(Vec<u8>, u64, Duration)> {
        let start = Instant::now();
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())?
            .to_indexed()?;

        let spec = format!("{snapshot_id}:{file_path}");
        let node = repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate file '{spec}'"))?;

        let total_size = node.meta.size;
        let open_file = repo.open_file(&node)?;
        let bytes = repo.read_file_at(&open_file, offset, max_bytes)?;

        Ok((bytes.to_vec(), total_size, start.elapsed()))
    }

    /// Extract a single file into a protected read-only temporary path for instant opening
    /// with its associated desktop application without extracting the whole backup.
    pub fn extract_file_ephemeral(
        &self,
        snapshot_id: &str,
        file_path: &str,
    ) -> Result<(PathBuf, u64, Duration)> {
        let start = Instant::now();
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())?
            .to_indexed()?;

        let spec = format!("{snapshot_id}:{file_path}");
        let node = repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate file '{spec}'"))?;

        let file_name = Path::new(file_path)
            .file_name()
            .map(|s| s.to_string_lossy().to_string())
            .unwrap_or_else(|| "aoni-preview.bin".to_string());

        let temp_dir = std::env::temp_dir()
            .join("AoniBackup-Open")
            .join(uuid::Uuid::new_v4().to_string());
        std::fs::create_dir_all(&temp_dir)?;
        let out_path = temp_dir.join(file_name);

        {
            let mut file = std::fs::File::create(&out_path)?;
            repo.dump(&node, &mut file)?;
        }

        // Mark read-only so users don't accidentally edit an ephemeral preview thinking it persists.
        if let Ok(meta) = std::fs::metadata(&out_path) {
            let mut perms = meta.permissions();
            perms.set_readonly(true);
            let _ = std::fs::set_permissions(&out_path, perms);
        }

        Ok((out_path, node.meta.size, start.elapsed()))
    }

    /// Restore a snapshot (or subpath) to a new destination directory.
    pub fn restore(
        &self,
        snapshot_id: &str,
        subpath: Option<&str>,
        destination: &Path,
    ) -> Result<RestoreReport> {
        let start = Instant::now();
        let backends = self.backends()?;
        let repo_opts = self.repo_options();

        let repo = Repository::new(&repo_opts, &backends)?
            .open(&self.credentials())?
            .to_indexed()?;

        let spec = match subpath {
            Some(p) if !p.is_empty() => format!("{snapshot_id}:{p}"),
            _ => snapshot_id.to_string(),
        };
        let node = repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate '{spec}'"))?;

        let ls_opts = LsOptions::default();
        let ls = repo.ls(&node, &ls_opts)?;

        let dest = LocalDestination::new(
            destination
                .to_str()
                .context("destination path is not valid UTF-8")?,
            true,
            !node.is_dir(),
        )?;

        let restore_opts = RestoreOptions::default();
        let plan = repo.prepare_restore(&restore_opts, ls.clone(), &dest, false)?;
        repo.restore(plan, &restore_opts, ls, &dest)?;

        Ok(RestoreReport {
            duration_ms: start.elapsed().as_millis(),
            destination: destination.to_string_lossy().to_string(),
        })
    }
}

/// An already-opened, indexed repository kept in memory for instant browsing and previews
/// without paying `scrypt` key derivation or index reload on every UI click.
pub struct OpenedRepo {
    repo: Repository<IndexedFullStatus>,
}

impl OpenedRepo {
    pub fn list_snapshots(&self) -> Result<Vec<SnapshotSummary>> {
        let mut snaps = self
            .repo
            .get_all_snapshots()
            .context("failed to load snapshots")?;
        snaps.sort_by(|a, b| b.time.cmp(&a.time));

        Ok(snaps
            .into_iter()
            .map(|s| {
                let id_str = s.id.to_string();
                let short_id = id_str.chars().take(8).collect();
                SnapshotSummary {
                    id: id_str,
                    short_id,
                    tree_id: s.tree.to_string(),
                    time: s.time.to_string(),
                    hostname: s.hostname,
                    paths: s.paths.iter().map(|p| p.to_string()).collect(),
                    tags: s.tags.iter().map(|t| t.to_string()).collect(),
                    total_files: s.summary.as_ref().map(|m| m.total_files_processed),
                    total_bytes: s.summary.as_ref().map(|m| m.total_bytes_processed),
                }
            })
            .collect())
    }

    pub fn list_files(
        &self,
        snapshot_id: &str,
        subpath: Option<&str>,
        recursive: bool,
    ) -> Result<Vec<FileEntry>> {
        let spec = match subpath {
            Some(p) if !p.is_empty() => format!("{snapshot_id}:{p}"),
            _ => snapshot_id.to_string(),
        };
        let node = self
            .repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate '{spec}'"))?;

        let mut ls_opts = LsOptions::default();
        ls_opts.recursive = recursive;

        let mut entries = Vec::new();
        for item in self.repo.ls(&node, &ls_opts)? {
            let (path, n) = item?;
            entries.push(FileEntry {
                path: path.to_string_lossy().to_string(),
                is_dir: matches!(n.node_type, NodeType::Dir),
                size: n.meta.size,
                mtime: n.meta.mtime.map(|t| t.to_string()),
            });
        }
        Ok(entries)
    }

    pub fn read_file_bytes(
        &self,
        snapshot_id: &str,
        file_path: &str,
        offset: usize,
        max_bytes: usize,
    ) -> Result<(Vec<u8>, u64, Duration)> {
        let start = Instant::now();
        let spec = format!("{snapshot_id}:{file_path}");
        let node = self
            .repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate file '{spec}'"))?;

        let total_size = node.meta.size;
        let open_file = self.repo.open_file(&node)?;
        let bytes = self.repo.read_file_at(&open_file, offset, max_bytes)?;
        Ok((bytes.to_vec(), total_size, start.elapsed()))
    }

    pub fn extract_file_ephemeral(
        &self,
        snapshot_id: &str,
        file_path: &str,
    ) -> Result<(PathBuf, u64, Duration)> {
        let start = Instant::now();
        let spec = format!("{snapshot_id}:{file_path}");
        let node = self
            .repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate file '{spec}'"))?;

        let file_name = Path::new(file_path)
            .file_name()
            .map(|s| s.to_string_lossy().to_string())
            .unwrap_or_else(|| "aoni-preview.bin".to_string());

        let temp_dir = std::env::temp_dir()
            .join("AoniBackup-Open")
            .join(uuid::Uuid::new_v4().to_string());
        std::fs::create_dir_all(&temp_dir)?;
        let out_path = temp_dir.join(file_name);

        {
            let mut file = std::fs::File::create(&out_path)?;
            self.repo.dump(&node, &mut file)?;
        }

        if let Ok(meta) = std::fs::metadata(&out_path) {
            let mut perms = meta.permissions();
            perms.set_readonly(true);
            let _ = std::fs::set_permissions(&out_path, perms);
        }

        Ok((out_path, node.meta.size, start.elapsed()))
    }

    pub fn restore(
        &self,
        snapshot_id: &str,
        subpath: Option<&str>,
        destination: &Path,
    ) -> Result<RestoreReport> {
        let start = Instant::now();
        let spec = match subpath {
            Some(p) if !p.is_empty() => format!("{snapshot_id}:{p}"),
            _ => snapshot_id.to_string(),
        };
        let node = self
            .repo
            .node_from_snapshot_path(&spec, |_| true)
            .with_context(|| format!("failed to locate '{spec}'"))?;

        let ls_opts = LsOptions::default();
        let ls = self.repo.ls(&node, &ls_opts)?;

        let dest = LocalDestination::new(
            destination
                .to_str()
                .context("destination path is not valid UTF-8")?,
            true,
            !node.is_dir(),
        )?;

        let restore_opts = RestoreOptions::default();
        let plan = self.repo.prepare_restore(&restore_opts, ls.clone(), &dest, false)?;
        self.repo.restore(plan, &restore_opts, ls, &dest)?;

        Ok(RestoreReport {
            duration_ms: start.elapsed().as_millis(),
            destination: destination.to_string_lossy().to_string(),
        })
    }
}

/// Recursively compute total bytes on disk for a local directory (for benchmark metrics).
pub fn dir_size_bytes(path: &Path) -> Result<u64> {
    let mut total = 0u64;
    if path.is_file() {
        return Ok(path.metadata()?.len());
    }
    if !path.exists() {
        return Ok(0);
    }
    let mut stack = vec![path.to_path_buf()];
    while let Some(dir) = stack.pop() {
        if let Ok(entries) = std::fs::read_dir(&dir) {
            for entry in entries.flatten() {
                if let Ok(ft) = entry.file_type() {
                    if ft.is_file() {
                        if let Ok(m) = entry.metadata() {
                            total = total.saturating_add(m.len());
                        }
                    } else if ft.is_dir() && !ft.is_symlink() {
                        stack.push(entry.path());
                    }
                }
            }
        }
    }
    Ok(total)
}
