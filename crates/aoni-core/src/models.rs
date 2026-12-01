use serde::{Deserialize, Serialize};

/// Configured backup repository (typically one unified repository per destination).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RepositoryConfig {
    pub id: String,
    pub name: String,
    /// Local path, mounted drive (e.g. `P:\...`), or UNC/SMB share (`\\nas\...`).
    pub path: String,
    /// Zstandard compression level (1..=22, default 3).
    #[serde(default = "default_zstd_level")]
    pub zstd_level: i32,
    /// Optional minimum free space required on destination before starting backup.
    #[serde(default)]
    pub min_free_bytes: Option<u64>,
    /// Optional explicit cache directory (mainly useful for remote/SMB/cloud destinations).
    #[serde(default)]
    pub cache_dir: Option<String>,
    pub created_at: String,
}

fn default_zstd_level() -> i32 {
    3
}

/// Schedule trigger for a backup task.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum ScheduleConfig {
    Manual,
    Daily {
        hour: u8,
        minute: u8,
    },
    Weekly {
        /// ISO weekday: 1 = Monday .. 7 = Sunday.
        days: Vec<u8>,
        hour: u8,
        minute: u8,
    },
    Interval {
        minutes: u32,
    },
}

impl Default for ScheduleConfig {
    fn default() -> Self {
        Self::Manual
    }
}

/// Retention policy: minimum daily window + N distinct monthly versions by real content change.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RetentionPolicy {
    /// Minimum number of recent days of snapshots to always keep (e.g. 35).
    #[serde(default = "default_daily_min_days")]
    pub daily_min_days: u32,
    /// Number of distinct monthly versions (by root `tree_id`) to keep without time expiry
    /// (e.g. 6 for normal tasks, 24 for critical/code tasks).
    #[serde(default = "default_monthly_distinct_keep")]
    pub monthly_distinct_keep: u32,
    /// Automatically delete expired snapshots and prune unreferenced packs after a clean run.
    #[serde(default = "default_true")]
    pub auto_prune: bool,
}

fn default_daily_min_days() -> u32 {
    35
}

fn default_monthly_distinct_keep() -> u32 {
    6
}

fn default_true() -> bool {
    true
}

impl Default for RetentionPolicy {
    fn default() -> Self {
        Self {
            daily_min_days: default_daily_min_days(),
            monthly_distinct_keep: default_monthly_distinct_keep(),
            auto_prune: true,
        }
    }
}

/// Pre-backup or post-backup external script/command hook.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct HookConfig {
    pub command: String,
    #[serde(default)]
    pub args: Vec<String>,
    /// Maximum runtime in seconds before killing the hook process.
    #[serde(default = "default_hook_timeout")]
    pub timeout_secs: u64,
    /// Exit codes that indicate a partial/warning capture rather than a fatal failure.
    /// Defaults to `[2]`.
    #[serde(default = "default_partial_exit_codes")]
    pub partial_exit_codes: Vec<i32>,
    /// For pre-hooks: cancel the task if the hook fails (non-zero and not partial).
    #[serde(default = "default_true")]
    pub cancel_on_error: bool,
    /// For post-hooks: skip execution if the backup run failed.
    #[serde(default = "default_true")]
    pub skip_on_error: bool,
}

fn default_hook_timeout() -> u64 {
    3600
}

fn default_partial_exit_codes() -> Vec<i32> {
    vec![2]
}

/// Backup task definition supporting multiple sources, exclusions, hooks and multiple destinations.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct TaskConfig {
    pub id: String,
    pub name: String,
    #[serde(default = "default_true")]
    pub enabled: bool,
    pub sources: Vec<String>,
    #[serde(default)]
    pub excludes: Vec<String>,
    #[serde(default)]
    pub follow_symlinks: bool,
    /// Reserved for Windows VSS integration (Phase 2).
    #[serde(default)]
    pub use_vss: bool,
    /// One or more destination repository IDs (native multi-destination support).
    pub repository_ids: Vec<String>,
    #[serde(default)]
    pub schedule: ScheduleConfig,
    #[serde(default)]
    pub retention: RetentionPolicy,
    #[serde(default)]
    pub pre_hooks: Vec<HookConfig>,
    #[serde(default)]
    pub post_hooks: Vec<HookConfig>,
    pub created_at: String,
    pub updated_at: String,
}

/// Overall execution outcome of a task or single destination.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum RunStatus {
    Running,
    Success,
    Partial,
    Failed,
    Cancelled,
}

impl RunStatus {
    pub fn as_str(&self) -> &'static str {
        match self {
            Self::Running => "running",
            Self::Success => "success",
            Self::Partial => "partial",
            Self::Failed => "failed",
            Self::Cancelled => "cancelled",
        }
    }

    pub fn from_str_lossy(s: &str) -> Self {
        match s {
            "running" => Self::Running,
            "success" => Self::Success,
            "partial" => Self::Partial,
            "cancelled" => Self::Cancelled,
            _ => Self::Failed,
        }
    }
}

/// Result of backing up a task into a single destination repository.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DestinationRunResult {
    pub repository_id: String,
    pub repository_name: String,
    pub repository_path: String,
    pub status: RunStatus,
    pub snapshot_id: Option<String>,
    pub tree_id: Option<String>,
    pub files_new: u64,
    pub files_changed: u64,
    pub files_unmodified: u64,
    pub total_files: u64,
    pub total_bytes: u64,
    pub data_added_packed_bytes: u64,
    pub duration_ms: u128,
    pub pruned_snapshots: usize,
    pub error_message: Option<String>,
}

/// Persisted record of a task execution across all its destinations.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct TaskRunRecord {
    pub id: String,
    pub task_id: String,
    pub task_name: String,
    pub started_at: String,
    pub finished_at: Option<String>,
    pub status: RunStatus,
    pub destination_results: Vec<DestinationRunResult>,
    pub summary: Option<String>,
}

/// Individual log line linked to a task run.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LogEntry {
    pub id: i64,
    pub run_id: String,
    pub timestamp: String,
    pub level: String,
    pub message: String,
}

/// Portable configuration export (never includes passwords or encryption keys).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ConfigExportBundle {
    pub schema_version: u32,
    pub exported_at: String,
    pub repositories: Vec<RepositoryConfig>,
    pub tasks: Vec<TaskConfig>,
    pub sha256: String,
}
