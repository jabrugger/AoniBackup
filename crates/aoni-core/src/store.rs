use std::path::{Path, PathBuf};

use anyhow::{Context, Result};
use jiff::Timestamp;
use rusqlite::{Connection, OptionalExtension, params};
use sha2::{Digest, Sha256};

use crate::models::{
    ConfigExportBundle, DestinationRunResult, LogEntry, RepositoryConfig, RunStatus, TaskConfig,
    TaskRunRecord,
};

const CURRENT_SCHEMA_VERSION: i64 = 1;

/// SQLite WAL-backed configuration, run history, and log store.
pub struct Store {
    conn: Connection,
}

impl Store {
    /// Open (or create) the AoniBackup SQLite database at `path` in WAL mode.
    pub fn open(path: &Path) -> Result<Self> {
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent).with_context(|| {
                format!("failed to create database directory '{}'", parent.display())
            })?;
        }
        let conn = Connection::open(path)
            .with_context(|| format!("failed to open SQLite database '{}'", path.display()))?;
        let store = Self { conn };
        store.configure_and_migrate()?;
        Ok(store)
    }

    /// Open an in-memory SQLite database (for unit/integration tests).
    pub fn open_in_memory() -> Result<Self> {
        let conn = Connection::open_in_memory()?;
        let store = Self { conn };
        store.configure_and_migrate()?;
        Ok(store)
    }

    /// Default per-user database location (`%LOCALAPPDATA%\AoniBackup\aoni.db` on Windows).
    pub fn default_db_path() -> Result<PathBuf> {
        let base = dirs::data_local_dir()
            .context("could not resolve local application data directory")?;
        Ok(base.join("AoniBackup").join("aoni.db"))
    }

    fn configure_and_migrate(&self) -> Result<()> {
        self.conn.execute_batch(
            "PRAGMA journal_mode = WAL;
             PRAGMA synchronous = NORMAL;
             PRAGMA foreign_keys = ON;
             PRAGMA busy_timeout = 5000;",
        )?;

        self.conn.execute_batch(
            "CREATE TABLE IF NOT EXISTS schema_meta (
                key   TEXT PRIMARY KEY,
                value TEXT NOT NULL
            );

            CREATE TABLE IF NOT EXISTS repositories (
                id             TEXT PRIMARY KEY,
                name           TEXT NOT NULL UNIQUE,
                path           TEXT NOT NULL,
                zstd_level     INTEGER NOT NULL DEFAULT 3,
                min_free_bytes INTEGER,
                cache_dir      TEXT,
                created_at     TEXT NOT NULL
            );

            CREATE TABLE IF NOT EXISTS tasks (
                id          TEXT PRIMARY KEY,
                name        TEXT NOT NULL UNIQUE,
                enabled     INTEGER NOT NULL DEFAULT 1,
                config_json TEXT NOT NULL,
                created_at  TEXT NOT NULL,
                updated_at  TEXT NOT NULL
            );

            CREATE TABLE IF NOT EXISTS task_runs (
                id           TEXT PRIMARY KEY,
                task_id      TEXT NOT NULL,
                task_name    TEXT NOT NULL,
                started_at   TEXT NOT NULL,
                finished_at  TEXT,
                status       TEXT NOT NULL,
                results_json TEXT NOT NULL,
                summary      TEXT
            );

            CREATE INDEX IF NOT EXISTS idx_task_runs_task_started
                ON task_runs (task_id, started_at DESC);

            CREATE TABLE IF NOT EXISTS run_logs (
                id        INTEGER PRIMARY KEY AUTOINCREMENT,
                run_id    TEXT NOT NULL,
                timestamp TEXT NOT NULL,
                level     TEXT NOT NULL,
                message   TEXT NOT NULL,
                FOREIGN KEY (run_id) REFERENCES task_runs(id) ON DELETE CASCADE
            );

            CREATE INDEX IF NOT EXISTS idx_run_logs_run_id
                ON run_logs (run_id, id ASC);",
        )?;

        self.conn.execute(
            "INSERT OR REPLACE INTO schema_meta (key, value) VALUES ('schema_version', ?1)",
            params![CURRENT_SCHEMA_VERSION.to_string()],
        )?;

        Ok(())
    }

    // ---- Repositories ----

    pub fn upsert_repository(&self, repo: &RepositoryConfig) -> Result<()> {
        self.conn.execute(
            "INSERT INTO repositories (id, name, path, zstd_level, min_free_bytes, cache_dir, created_at)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)
             ON CONFLICT(id) DO UPDATE SET
               name = excluded.name,
               path = excluded.path,
               zstd_level = excluded.zstd_level,
               min_free_bytes = excluded.min_free_bytes,
               cache_dir = excluded.cache_dir",
            params![
                repo.id,
                repo.name,
                repo.path,
                repo.zstd_level,
                repo.min_free_bytes.map(|v| v as i64),
                repo.cache_dir,
                repo.created_at,
            ],
        )?;
        Ok(())
    }

    pub fn list_repositories(&self) -> Result<Vec<RepositoryConfig>> {
        let mut stmt = self.conn.prepare(
            "SELECT id, name, path, zstd_level, min_free_bytes, cache_dir, created_at
             FROM repositories ORDER BY name ASC",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok(RepositoryConfig {
                id: row.get(0)?,
                name: row.get(1)?,
                path: row.get(2)?,
                zstd_level: row.get(3)?,
                min_free_bytes: row.get::<_, Option<i64>>(4)?.map(|v| v as u64),
                cache_dir: row.get(5)?,
                created_at: row.get(6)?,
            })
        })?;

        let mut out = Vec::new();
        for r in rows {
            out.push(r?);
        }
        Ok(out)
    }

    pub fn get_repository(&self, id_or_name: &str) -> Result<Option<RepositoryConfig>> {
        self.conn
            .query_row(
                "SELECT id, name, path, zstd_level, min_free_bytes, cache_dir, created_at
                 FROM repositories WHERE id = ?1 OR name = ?1",
                params![id_or_name],
                |row| {
                    Ok(RepositoryConfig {
                        id: row.get(0)?,
                        name: row.get(1)?,
                        path: row.get(2)?,
                        zstd_level: row.get(3)?,
                        min_free_bytes: row.get::<_, Option<i64>>(4)?.map(|v| v as u64),
                        cache_dir: row.get(5)?,
                        created_at: row.get(6)?,
                    })
                },
            )
            .optional()
            .map_err(Into::into)
    }

    pub fn delete_repository(&self, id: &str) -> Result<bool> {
        let affected = self
            .conn
            .execute("DELETE FROM repositories WHERE id = ?1", params![id])?;
        Ok(affected > 0)
    }

    // ---- Tasks ----

    pub fn upsert_task(&self, task: &TaskConfig) -> Result<()> {
        let config_json = serde_json::to_string(task)?;
        self.conn.execute(
            "INSERT INTO tasks (id, name, enabled, config_json, created_at, updated_at)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6)
             ON CONFLICT(id) DO UPDATE SET
               name = excluded.name,
               enabled = excluded.enabled,
               config_json = excluded.config_json,
               updated_at = excluded.updated_at",
            params![
                task.id,
                task.name,
                if task.enabled { 1 } else { 0 },
                config_json,
                task.created_at,
                task.updated_at,
            ],
        )?;
        Ok(())
    }

    pub fn list_tasks(&self) -> Result<Vec<TaskConfig>> {
        let mut stmt = self
            .conn
            .prepare("SELECT config_json FROM tasks ORDER BY name ASC")?;
        let rows = stmt.query_map([], |row| row.get::<_, String>(0))?;
        let mut out = Vec::new();
        for json in rows {
            out.push(serde_json::from_str(&json?)?);
        }
        Ok(out)
    }

    pub fn get_task(&self, id_or_name: &str) -> Result<Option<TaskConfig>> {
        let json: Option<String> = self
            .conn
            .query_row(
                "SELECT config_json FROM tasks WHERE id = ?1 OR name = ?1",
                params![id_or_name],
                |row| row.get(0),
            )
            .optional()?;
        match json {
            Some(j) => Ok(Some(serde_json::from_str(&j)?)),
            None => Ok(None),
        }
    }

    pub fn delete_task(&self, id: &str) -> Result<bool> {
        let affected = self
            .conn
            .execute("DELETE FROM tasks WHERE id = ?1", params![id])?;
        Ok(affected > 0)
    }

    // ---- Runs & Logs ----

    pub fn create_run(&self, run: &TaskRunRecord) -> Result<()> {
        let results_json = serde_json::to_string(&run.destination_results)?;
        self.conn.execute(
            "INSERT INTO task_runs (id, task_id, task_name, started_at, finished_at, status, results_json, summary)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)",
            params![
                run.id,
                run.task_id,
                run.task_name,
                run.started_at,
                run.finished_at,
                run.status.as_str(),
                results_json,
                run.summary,
            ],
        )?;
        Ok(())
    }

    pub fn update_run(&self, run: &TaskRunRecord) -> Result<()> {
        let results_json = serde_json::to_string(&run.destination_results)?;
        self.conn.execute(
            "UPDATE task_runs
             SET finished_at = ?2, status = ?3, results_json = ?4, summary = ?5
             WHERE id = ?1",
            params![
                run.id,
                run.finished_at,
                run.status.as_str(),
                results_json,
                run.summary,
            ],
        )?;
        Ok(())
    }

    pub fn list_runs(&self, task_id: Option<&str>, limit: usize) -> Result<Vec<TaskRunRecord>> {
        let mut out = Vec::new();
        if let Some(tid) = task_id {
            let mut stmt = self.conn.prepare(
                "SELECT id, task_id, task_name, started_at, finished_at, status, results_json, summary
                 FROM task_runs WHERE task_id = ?1 ORDER BY started_at DESC LIMIT ?2",
            )?;
            let rows = stmt.query_map(params![tid, limit as i64], map_run_row)?;
            for r in rows {
                out.push(r?);
            }
        } else {
            let mut stmt = self.conn.prepare(
                "SELECT id, task_id, task_name, started_at, finished_at, status, results_json, summary
                 FROM task_runs ORDER BY started_at DESC LIMIT ?1",
            )?;
            let rows = stmt.query_map(params![limit as i64], map_run_row)?;
            for r in rows {
                out.push(r?);
            }
        }
        Ok(out)
    }

    pub fn append_log(&self, run_id: &str, level: &str, message: &str) -> Result<()> {
        let ts = Timestamp::now().to_string();
        self.conn.execute(
            "INSERT INTO run_logs (run_id, timestamp, level, message) VALUES (?1, ?2, ?3, ?4)",
            params![run_id, ts, level, message],
        )?;
        Ok(())
    }

    pub fn list_logs(&self, run_id: &str) -> Result<Vec<LogEntry>> {
        let mut stmt = self.conn.prepare(
            "SELECT id, run_id, timestamp, level, message
             FROM run_logs WHERE run_id = ?1 ORDER BY id ASC",
        )?;
        let rows = stmt.query_map(params![run_id], |row| {
            Ok(LogEntry {
                id: row.get(0)?,
                run_id: row.get(1)?,
                timestamp: row.get(2)?,
                level: row.get(3)?,
                message: row.get(4)?,
            })
        })?;
        let mut out = Vec::new();
        for r in rows {
            out.push(r?);
        }
        Ok(out)
    }

    /// Export repositories and tasks (without secrets) with a SHA-256 integrity hash.
    pub fn export_config(&self) -> Result<ConfigExportBundle> {
        let repositories = self.list_repositories()?;
        let tasks = self.list_tasks()?;
        let exported_at = Timestamp::now().to_string();

        #[derive(serde::Serialize)]
        struct Payload<'a> {
            schema_version: u32,
            repositories: &'a [RepositoryConfig],
            tasks: &'a [TaskConfig],
        }

        let canonical = serde_json::to_vec(&Payload {
            schema_version: CURRENT_SCHEMA_VERSION as u32,
            repositories: &repositories,
            tasks: &tasks,
        })?;
        let digest = Sha256::digest(&canonical);

        Ok(ConfigExportBundle {
            schema_version: CURRENT_SCHEMA_VERSION as u32,
            exported_at,
            repositories,
            tasks,
            sha256: hex::encode(digest),
        })
    }
}

fn map_run_row(row: &rusqlite::Row<'_>) -> rusqlite::Result<TaskRunRecord> {
    let status_str: String = row.get(5)?;
    let results_json: String = row.get(6)?;
    let destination_results: Vec<DestinationRunResult> =
        serde_json::from_str(&results_json).unwrap_or_default();
    Ok(TaskRunRecord {
        id: row.get(0)?,
        task_id: row.get(1)?,
        task_name: row.get(2)?,
        started_at: row.get(3)?,
        finished_at: row.get(4)?,
        status: RunStatus::from_str_lossy(&status_str),
        destination_results,
        summary: row.get(7)?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::models::{RetentionPolicy, ScheduleConfig};

    #[test]
    fn crud_repositories_tasks_runs_and_export() {
        let store = Store::open_in_memory().unwrap();
        let now = Timestamp::now().to_string();

        let repo = RepositoryConfig {
            id: "repo-1".into(),
            name: "LocalDisk".into(),
            path: r"E:\AoniBackup".into(),
            zstd_level: 3,
            min_free_bytes: Some(1024 * 1024 * 1024),
            cache_dir: None,
            created_at: now.clone(),
        };
        store.upsert_repository(&repo).unwrap();
        assert_eq!(store.get_repository("LocalDisk").unwrap(), Some(repo.clone()));

        let task = TaskConfig {
            id: "task-1".into(),
            name: "Sistemas".into(),
            enabled: true,
            sources: vec![r"C:\sistemas".into()],
            excludes: vec!["*.tmp".into()],
            follow_symlinks: false,
            use_vss: true,
            repository_ids: vec!["repo-1".into()],
            schedule: ScheduleConfig::Daily { hour: 17, minute: 0 },
            retention: RetentionPolicy {
                daily_min_days: 35,
                monthly_distinct_keep: 24,
                auto_prune: true,
            },
            pre_hooks: vec![],
            post_hooks: vec![],
            created_at: now.clone(),
            updated_at: now.clone(),
        };
        store.upsert_task(&task).unwrap();
        assert_eq!(store.get_task("Sistemas").unwrap(), Some(task));

        let run = TaskRunRecord {
            id: "run-1".into(),
            task_id: "task-1".into(),
            task_name: "Sistemas".into(),
            started_at: now,
            finished_at: None,
            status: RunStatus::Running,
            destination_results: vec![],
            summary: None,
        };
        store.create_run(&run).unwrap();
        store.append_log("run-1", "INFO", "Started task").unwrap();
        assert_eq!(store.list_logs("run-1").unwrap().len(), 1);

        let bundle = store.export_config().unwrap();
        assert_eq!(bundle.repositories.len(), 1);
        assert_eq!(bundle.tasks.len(), 1);
        assert_eq!(bundle.sha256.len(), 64);
    }
}
