#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace aoni {

// ---- UTF-8 <-> UTF-16 helpers for Win32 Unicode APIs ----
std::wstring utf8_to_wide(const std::string& utf8);
std::string wide_to_utf8(const std::wstring& wide);
std::string now_utc_iso();
int64_t now_unix_secs();
std::string format_unix_local(int64_t unix_secs);
std::string year_month_local(int64_t unix_secs);

struct RepositoryConfig {
    std::string id;
    std::string name;
    std::string path;
    int zstd_level = 3;
    std::optional<uint64_t> min_free_bytes;
    std::string created_at;
    std::string net_user; // network share account; its password lives in the credential store
};

enum class ScheduleKind { Manual, Daily, Weekly, Interval };

struct ScheduleConfig {
    ScheduleKind kind = ScheduleKind::Manual;
    int hour = 18;
    int minute = 0;
    std::vector<int> days; // ISO 1=Mon..7=Sun
    int interval_minutes = 60;
    bool run_if_missed = true;
};

struct RetentionPolicy {
    uint32_t daily_min_days = 35;
    uint32_t monthly_distinct_keep = 6;
    bool auto_prune = true;
};

struct HookConfig {
    std::string command;
    std::vector<std::string> args;
    uint64_t timeout_secs = 3600;
    std::vector<int> partial_exit_codes = {2};
    bool cancel_on_error = true;
    bool skip_on_error = true;
};

struct TaskConfig {
    std::string id;
    std::string name;
    bool enabled = true;
    std::vector<std::string> sources;
    std::vector<std::string> excludes;
    // Files relative to a single source directory, compared byte-for-byte before post-hooks.
    std::vector<std::string> verify_files;
    bool use_vss = false;
    std::vector<std::string> repository_ids;
    ScheduleConfig schedule;
    RetentionPolicy retention;
    std::vector<HookConfig> pre_hooks;
    std::vector<HookConfig> post_hooks;
    std::string created_at;
    std::string updated_at;
};

enum class RunStatus { Running, Success, Partial, Failed, Cancelled };

inline std::string run_status_str(RunStatus s) {
    switch (s) {
        case RunStatus::Running: return "running";
        case RunStatus::Success: return "success";
        case RunStatus::Partial: return "partial";
        case RunStatus::Cancelled: return "cancelled";
        default: return "failed";
    }
}

inline RunStatus run_status_from_str(const std::string& s) {
    if (s == "running") return RunStatus::Running;
    if (s == "success") return RunStatus::Success;
    if (s == "partial") return RunStatus::Partial;
    if (s == "cancelled") return RunStatus::Cancelled;
    return RunStatus::Failed;
}

struct DestinationRunResult {
    std::string repository_id;
    std::string repository_name;
    std::string repository_path;
    RunStatus status = RunStatus::Failed;
    std::optional<std::string> snapshot_id;
    std::optional<std::string> tree_id;
    uint64_t files_new = 0;
    uint64_t files_changed = 0;
    uint64_t files_unmodified = 0;
    uint64_t total_files = 0;
    uint64_t total_bytes = 0;
    uint64_t data_added_packed_bytes = 0;
    uint64_t duration_ms = 0;
    size_t pruned_snapshots = 0;
    std::optional<std::string> error_message;
};

struct TaskRunRecord {
    std::string id;
    std::string task_id;
    std::string task_name;
    std::string started_at;
    int64_t started_unix = 0;
    std::optional<std::string> finished_at;
    RunStatus status = RunStatus::Running;
    std::vector<DestinationRunResult> destination_results;
    std::optional<std::string> summary;
};

struct LogEntry {
    int64_t id = 0;
    std::string run_id;
    std::string timestamp;
    std::string level;
    std::string message;
};

struct FileEntry {
    std::string path;
    bool is_dir = false;
    uint64_t size = 0;
    int64_t mtime_ns = 0;
    std::vector<std::string> chunks; // BLAKE3 hex hashes
};

struct SnapshotSummary {
    std::string id;
    std::string short_id;
    std::string tree_id;
    std::string time_utc;
    int64_t time_unix = 0;
    std::string hostname;
    std::string task_id;
    std::string task_name;
    std::vector<std::string> sources;
    std::vector<std::string> tags;
    uint64_t total_files = 0;
    uint64_t total_bytes = 0;
};

struct BackupReport {
    std::string snapshot_id;
    std::string tree_id;
    uint64_t duration_ms = 0;
    uint64_t files_new = 0;
    uint64_t files_changed = 0;
    uint64_t files_unmodified = 0;
    uint64_t files_failed = 0;
    std::vector<std::string> failed_files;
    std::string tag_error; // partial, but the snapshot could not be tagged as such
    uint64_t total_files_processed = 0;
    uint64_t total_bytes_processed = 0;
    uint64_t data_added_bytes = 0;
    uint64_t data_added_packed_bytes = 0;
    uint64_t repo_size_bytes = 0;
};

struct CheckReport {
    bool ok = false;
    bool locked = false; // not verified: another process or computer is using the repository
    uint64_t duration_ms = 0;
    bool read_data = false;
    size_t snapshots_checked = 0;
    size_t chunks_checked = 0;
    std::string details;
};

struct RestoreReport {
    uint64_t duration_ms = 0;
    std::string destination;
    uint64_t files_restored = 0;
    uint64_t bytes_restored = 0;
};

struct ConfigExportBundle {
    uint32_t schema_version = 1;
    std::string exported_at;
    std::vector<RepositoryConfig> repositories;
    std::vector<TaskConfig> tasks;
    std::string sha256;
};

// JSON conversions
nlohmann::json to_json_schedule(const ScheduleConfig& s);
ScheduleConfig from_json_schedule(const nlohmann::json& j);
nlohmann::json to_json_task(const TaskConfig& t);
TaskConfig from_json_task(const nlohmann::json& j);
nlohmann::json to_json_repo(const RepositoryConfig& r);
nlohmann::json to_json_dest_result(const DestinationRunResult& d);
DestinationRunResult from_json_dest_result(const nlohmann::json& j);

} // namespace aoni
