import { invoke } from "@tauri-apps/api/core";
import { open, save } from "@tauri-apps/plugin-dialog";
import type {
  AddRepositoryResponse,
  CheckReport,
  FileEntry,
  FilePreviewResponse,
  HookConfig,
  LogEntry,
  OpenFileResponse,
  RepositoryConfig,
  RestoreReport,
  RetentionPolicy,
  ScheduleConfig,
  SnapshotSummary,
  TaskConfig,
  TaskRunRecord,
} from "./types";

export const api = {
  // Dialogs
  pickFolder: async (title: string): Promise<string | null> => {
    const selected = await open({ directory: true, multiple: false, title });
    return typeof selected === "string" ? selected : null;
  },
  pickSaveJson: async (defaultName: string): Promise<string | null> => {
    const selected = await save({
      defaultPath: defaultName,
      filters: [{ name: "JSON", extensions: ["json"] }],
    });
    return selected ?? null;
  },

  // Repositories
  listRepositories: () => invoke<RepositoryConfig[]>("list_repositories"),
  addRepository: (input: {
    name: string;
    path: string;
    zstd_level?: number;
    min_free_mib?: number | null;
    cache_dir?: string | null;
    recovery_key?: string | null;
  }) => invoke<AddRepositoryResponse>("add_repository", { input }),
  deleteRepository: (id: string) => invoke<boolean>("delete_repository", { id }),
  checkRepository: (repoId: string, readData: boolean) =>
    invoke<CheckReport>("check_repository", { repoId, readData }),

  // Tasks
  listTasks: () => invoke<TaskConfig[]>("list_tasks"),
  saveTask: (input: {
    id?: string | null;
    name: string;
    enabled: boolean;
    sources: string[];
    excludes: string[];
    follow_symlinks: boolean;
    use_vss: boolean;
    repository_ids: string[];
    schedule: ScheduleConfig;
    retention: RetentionPolicy;
    pre_hooks: HookConfig[];
    post_hooks: HookConfig[];
  }) => invoke<TaskConfig>("save_task", { input }),
  deleteTask: (id: string) => invoke<boolean>("delete_task", { id }),
  runTaskNow: (taskId: string) => invoke<TaskRunRecord>("run_task_now", { taskId }),

  // Runs & Logs
  listRuns: (taskId?: string | null, limit?: number) =>
    invoke<TaskRunRecord[]>("list_runs", { taskId: taskId ?? null, limit: limit ?? 50 }),
  listRunLogs: (runId: string) => invoke<LogEntry[]>("list_run_logs", { runId }),

  // Snapshot Explorer
  listSnapshots: (repoId: string) => invoke<SnapshotSummary[]>("list_snapshots", { repoId }),
  listSnapshotFiles: (
    repoId: string,
    snapshotId: string,
    subpath: string | null,
    recursive: boolean,
  ) =>
    invoke<FileEntry[]>("list_snapshot_files", {
      repoId,
      snapshotId,
      subpath,
      recursive,
    }),
  previewSnapshotFile: (repoId: string, snapshotId: string, filePath: string) =>
    invoke<FilePreviewResponse>("preview_snapshot_file", {
      repoId,
      snapshotId,
      filePath,
    }),
  openSnapshotFile: (repoId: string, snapshotId: string, filePath: string) =>
    invoke<OpenFileResponse>("open_snapshot_file", {
      repoId,
      snapshotId,
      filePath,
    }),
  restoreSnapshot: (
    repoId: string,
    snapshotId: string,
    subpath: string | null,
    destination: string,
  ) =>
    invoke<RestoreReport>("restore_snapshot", {
      repoId,
      snapshotId,
      subpath,
      destination,
    }),

  // Export config
  exportConfigFile: (destination: string) =>
    invoke<string>("export_config_file", { destination }),
};
