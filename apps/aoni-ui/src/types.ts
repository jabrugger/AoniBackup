export interface RepositoryConfig {
  id: string;
  name: string;
  path: string;
  zstd_level: number;
  min_free_bytes: number | null;
  cache_dir: string | null;
  created_at: string;
}

export interface AddRepositoryResponse {
  repository: RepositoryConfig;
  recovery_key: string;
}

export interface CheckReport {
  ok: boolean;
  duration_ms: number;
  read_data: boolean;
  details: string;
}

export type ScheduleConfig =
  | { kind: "manual" }
  | { kind: "daily"; hour: number; minute: number }
  | { kind: "weekly"; days: number[]; hour: number; minute: number }
  | { kind: "interval"; minutes: number };

export interface RetentionPolicy {
  daily_min_days: number;
  monthly_distinct_keep: number;
  auto_prune: boolean;
}

export interface HookConfig {
  command: string;
  args: string[];
  timeout_secs: number;
  partial_exit_codes: number[];
  cancel_on_error: boolean;
  skip_on_error: boolean;
}

export interface TaskConfig {
  id: string;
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
  created_at: string;
  updated_at: string;
}

export type RunStatus = "running" | "success" | "partial" | "failed" | "cancelled";

export interface DestinationRunResult {
  repository_id: string;
  repository_name: string;
  repository_path: string;
  status: RunStatus;
  snapshot_id: string | null;
  tree_id: string | null;
  files_new: number;
  files_changed: number;
  files_unmodified: number;
  total_files: number;
  total_bytes: number;
  data_added_packed_bytes: number;
  duration_ms: number;
  pruned_snapshots: number;
  error_message: string | null;
}

export interface TaskRunRecord {
  id: string;
  task_id: string;
  task_name: string;
  started_at: string;
  finished_at: string | null;
  status: RunStatus;
  destination_results: DestinationRunResult[];
  summary: string | null;
}

export interface LogEntry {
  id: number;
  run_id: string;
  timestamp: string;
  level: string;
  message: string;
}

export interface SnapshotSummary {
  id: string;
  short_id: string;
  tree_id: string;
  time: string;
  hostname: string;
  paths: string[];
  tags: string[];
  total_files: number | null;
  total_bytes: number | null;
}

export interface FileEntry {
  path: string;
  is_dir: boolean;
  size: number;
  mtime: string | null;
}

export interface FilePreviewResponse {
  kind: "text" | "image" | "binary";
  mime: string;
  content: string;
  bytes_read: number;
  total_size: number;
  truncated: boolean;
  duration_ms: number;
}

export interface OpenFileResponse {
  temp_path: string;
  size: number;
  duration_ms: number;
}

export interface RestoreReport {
  duration_ms: number;
  destination: string;
}

export function formatBytes(bytes: number | null | undefined): string {
  if (bytes == null || Number.isNaN(bytes)) return "—";
  const units = ["B", "KiB", "MiB", "GiB", "TiB"];
  let val = bytes;
  let i = 0;
  while (val >= 1024 && i < units.length - 1) {
    val /= 1024;
    i++;
  }
  return `${val.toFixed(i === 0 ? 0 : 2)} ${units[i]}`;
}

export function formatDuration(ms: number): string {
  if (ms < 1000) return `${Math.round(ms)} ms`;
  const secs = ms / 1000;
  if (secs < 60) return `${secs.toFixed(2)} s`;
  const mins = Math.floor(secs / 60);
  const rem = Math.round(secs % 60);
  return `${mins}m ${rem}s`;
}

export function formatDateTime(iso: string | null | undefined): string {
  if (!iso) return "—";
  // Strip bracketed timezone suffix produced by jiff::Zoned (e.g. [America/Argentina/Buenos_Aires])
  const cleaned = iso.replace(/\[.*\]$/, "");
  const d = new Date(cleaned);
  if (Number.isNaN(d.getTime())) return iso;
  return d.toLocaleString("es-AR", {
    year: "numeric",
    month: "2-digit",
    day: "2-digit",
    hour: "2-digit",
    minute: "2-digit",
    second: "2-digit",
  });
}

export function describeSchedule(s: ScheduleConfig): string {
  const pad = (n: number) => String(n).padStart(2, "0");
  switch (s.kind) {
    case "manual":
      return "Manual";
    case "daily":
      return `Diario ${pad(s.hour)}:${pad(s.minute)}`;
    case "weekly":
      return `Semanal ${pad(s.hour)}:${pad(s.minute)}`;
    case "interval":
      return `Cada ${s.minutes} min`;
  }
}
