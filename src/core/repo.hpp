#pragma once

#include "core/models.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace aoni {

struct BackupCancelledError : public std::runtime_error {
    BackupCancelledError() : std::runtime_error("Backup cancelled by user") {}
};

struct BackupProgress {
    std::string destination_name;
    uint64_t files_done = 0;
    uint64_t files_total = 0;
    uint64_t bytes_done = 0;
    uint64_t bytes_total = 0;
    uint64_t bytes_packed = 0;
    uint64_t elapsed_ms = 0;
    std::string current_file; // or what is being done, when there are no files to count
};

using ProgressCallback = std::function<void(const BackupProgress&)>;

struct SnapshotFull {
    SnapshotSummary summary;
    std::vector<FileEntry> entries;
};

enum class DiffKind { Added, Modified, Removed };

struct SnapshotDiffEntry {
    DiffKind kind = DiffKind::Added;
    std::string path;
    uint64_t old_size = 0;
    uint64_t new_size = 0;
};

struct SnapshotDiffReport {
    std::string base_snapshot_id;
    std::string target_snapshot_id;
    size_t added = 0;
    size_t modified = 0;
    size_t removed = 0;
    uint64_t duration_ms = 0;
    std::vector<SnapshotDiffEntry> entries;
};

enum class RestoreOverwrite {
    Always,
    IfChanged,
    Never,
};

/// Default exclusion patterns for common Windows temporary/system files and caches.
std::vector<std::string> default_windows_exclude_presets();

struct RepoLockInfo {
    std::string id;
    bool exclusive = false;
    std::string hostname;
    uint32_t pid = 0;
    int64_t created_unix = 0;
};

struct CompactReport {
    uint64_t duration_ms = 0;
    size_t packs_scanned = 0;
    size_t packs_removed_empty = 0;
    size_t packs_repacked = 0;
    size_t packs_created = 0;
    size_t live_chunks_moved = 0;
    uint64_t bytes_before = 0;
    uint64_t bytes_after = 0;
    uint64_t bytes_reclaimed = 0;
};

struct EngineProcessIsolationInfo {
    bool uses_handle_list = false;
    bool uses_kill_on_close_job = false;
};

/// RAII Win32 Job Object configured with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE so
/// child processes cannot survive if AoniBackup exits or crashes unexpectedly.
class ProcessJobGuard {
public:
    ProcessJobGuard();
    ~ProcessJobGuard();
    ProcessJobGuard(const ProcessJobGuard&) = delete;
    ProcessJobGuard& operator=(const ProcessJobGuard&) = delete;
    ProcessJobGuard(ProcessJobGuard&& other) noexcept;
    ProcessJobGuard& operator=(ProcessJobGuard&& other) noexcept;

    bool valid() const { return job_ != nullptr; }
    bool assign(void* process_handle) const;
    void close() noexcept;

private:
    void* job_ = nullptr; // HANDLE without leaking <windows.h>
};

/// Repository handle backed by the official BSD-2-Clause storage engine binary.
/// Preserves the existing AoniBackup API for GUI, Service, CLI, Explorer, and WebDAV.
class AoniRepo {
public:
    static std::filesystem::path engine_exe_path();
    static EngineProcessIsolationInfo process_isolation_info();

    /// With `same_chunks_as`, both repositories split files alike, so snapshots copied between
    /// them share their data with the ones backed up directly instead of taking up to twice the space.
    static void init(
        const std::string& repo_path, const std::string& password, int zstd_level = 3,
        const AoniRepo* same_chunks_as = nullptr);
    static std::unique_ptr<AoniRepo> open(const std::string& repo_path, const std::string& password, int zstd_level = 3);

    const std::string& path() const { return repo_path_; }
    const std::string& repo_id() const { return repo_id_; }
    bool shares_chunks_with(const AoniRepo& other) const { return chunker_polynomial_ == other.chunker_polynomial_; }
    int zstd_level() const { return zstd_level_; }
    /// Client-side guard persisted in `.aoni-policy.json` to prevent accidental prune/compact from AoniBackup.
    /// NOTE: This does NOT protect against ransomware or attackers with direct disk access.
    bool is_append_only() const { return append_only_; }
    void set_append_only(bool enabled);

    std::vector<RepoLockInfo> list_active_locks() const;
    void unlock_stale_locks() const;

    /// Run a deduplicated, zstd-compressed, encrypted backup.
    /// Always tags snapshots created with unread/locked files as `partial`.
    BackupReport backup(
        const std::vector<std::string>& sources,
        const std::vector<std::string>& excludes,
        const std::vector<std::string>& tags,
        const std::string& task_id,
        const std::string& task_name,
        const ProgressCallback& on_progress = nullptr,
        std::atomic<bool>* cancel_flag = nullptr,
        const std::string& destination_name = "",
        bool use_vss = false);

    std::vector<SnapshotSummary> list_snapshots(const std::string& filter_task_id = "") const;
    SnapshotFull load_snapshot(const std::string& snapshot_id) const;

    /// List only the direct children of `dir_path` (empty = snapshot root `/`) in a single
    /// non-recursive, lock-free engine call, sorted directories-first.
    std::vector<FileEntry> list_directory(
        const std::string& snapshot_id,
        const std::string& dir_path = "") const;

    /// Read a slice of a file inside a snapshot directly into memory (0 disk writes).
    /// Returns (bytes, total_file_size, duration_ms).
    std::tuple<std::vector<uint8_t>, uint64_t, double> read_file_bytes(
        const std::string& snapshot_id,
        const std::string& file_path,
        uint64_t offset,
        size_t max_bytes) const;

    /// Stream a byte range of a file inside a snapshot through a single engine dump process.
    /// Returns true on full delivery, false if `sink` returned false or an error occurred.
    bool stream_file_bytes(
        const std::string& snapshot_id,
        const std::string& file_path,
        uint64_t offset,
        uint64_t length,
        const std::function<bool(const uint8_t*, size_t)>& sink) const;

    /// Extract a single file into `%TEMP%\AoniBackup-Open\<uuid>\<name>` marked read-only.
    std::tuple<std::filesystem::path, uint64_t, double> extract_file_ephemeral(
        const std::string& snapshot_id,
        const std::string& file_path) const;

    RestoreReport restore(
        const std::string& snapshot_id,
        const std::string& subpath,
        const std::filesystem::path& destination,
        RestoreOverwrite overwrite = RestoreOverwrite::Always) const;

    /// Compare two snapshots and return added, modified, and removed files.
    SnapshotDiffReport diff_snapshots(
        const std::string& base_snapshot_id,
        const std::string& target_snapshot_id) const;

    /// Returns true when two snapshots have identical file/directory content (ignoring metadata-only changes such as mtime).
    bool snapshots_have_same_content(
        const std::string& base_snapshot_id,
        const std::string& target_snapshot_id) const;

    size_t delete_snapshots_and_prune(
        const std::vector<std::string>& snapshot_ids, std::atomic<bool>* cancel_flag = nullptr);
    /// Repack fragmented packs whose unused ratio exceeds `min_dead_ratio`.
    CompactReport compact(double min_dead_ratio = 0.35);
    /// Verify snapshot metadata and optionally verify `sample_percent` (1..100) of pack data.
    CheckReport check(
        bool read_data, int sample_percent = 100, std::atomic<bool>* cancel_flag = nullptr) const;
    /// Verify structure plus part `part` of `total` of the pack data (all parts cover everything).
    CheckReport check_data_part(int part, int total, std::atomic<bool>* cancel_flag = nullptr) const;
    /// Copy one snapshot of another repository into this one.
    std::string change_snapshot_tag(const std::string& id, const std::string& tag, bool add) const;
    void copy_snapshot_from(const AoniRepo& source, const std::string& snapshot_id,
                            std::atomic<bool>* cancel_flag = nullptr);

    static uint64_t dir_size_bytes(const std::filesystem::path& dir);

private:
    std::string repo_path_;
    std::string repo_id_;
    std::string chunker_polynomial_;
    std::string password_;
    int zstd_level_ = 3;
    bool append_only_ = false;
};

// Escape glob metacharacters (`[`, `*`, `?`) for restic CLI pattern flags (`--include`).
std::string escape_restic_glob_literal(const std::string& literal_path);
// Escape `$` as `$$` for restic `--iexclude-file` / `--exclude-file` (prevents os.ExpandEnv).
std::string escape_restic_exclude_file_dollars(const std::string& pattern);
// Escape a literal filesystem path used as a prefix inside restic `--iexclude-file`.
std::string escape_restic_exclude_file_literal(const std::string& literal_path);

} // namespace aoni
