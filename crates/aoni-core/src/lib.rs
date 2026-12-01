pub mod credentials;
pub mod engine;
pub mod hooks;
pub mod models;
pub mod power;
pub mod preflight;
pub mod retention;
pub mod runner;
pub mod scheduler;
pub mod store;

pub use credentials::{CredentialStore, MemoryCredentialStore, OsCredentialStore, generate_recovery_key};
pub use engine::{AoniEngine, BackupReport, CheckReport, FileEntry, OpenedRepo, RestoreReport, SnapshotSummary};
pub use hooks::{HookContext, HookOutcome, HookStatus, run_hook};
pub use models::{
    ConfigExportBundle, DestinationRunResult, HookConfig, LogEntry, RepositoryConfig,
    RetentionPolicy, RunStatus, ScheduleConfig, TaskConfig, TaskRunRecord,
};
pub use preflight::{PreflightReport, check_destination};
pub use retention::{RetentionCandidate, RetentionPlan, plan_retention};
pub use runner::{open_engine_for_repo, register_repository, run_task};
pub use store::Store;
