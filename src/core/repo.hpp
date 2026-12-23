#pragma once

#include "core/crypto.hpp"
#include "core/models.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace aoni {

class VssSnapshotSet;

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
    std::string current_file;
};

using ProgressCallback = std::function<void(const BackupProgress&)>;

struct ChunkLoc {
    std::string pack_id;
    uint64_t offset = 0;
    uint32_t packed_len = 0;
    uint32_t raw_len = 0;
    bool compressed = false;
};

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

/// Movable RAII guard representing an active lock file in `<repo>/locks/`.
class RepoLockGuard {
public:
    RepoLockGuard() = default;
    explicit RepoLockGuard(std::filesystem::path lock_file) : lock_file_(std::move(lock_file)) {}
    ~RepoLockGuard() { release(); }

    RepoLockGuard(const RepoLockGuard&) = delete;
    RepoLockGuard& operator=(const RepoLockGuard&) = delete;
    RepoLockGuard(RepoLockGuard&& other) noexcept : lock_file_(std::move(other.lock_file_)) {
        other.lock_file_.clear();
    }
    RepoLockGuard& operator=(RepoLockGuard&& other) noexcept {
        if (this != &other) {
            release();
            lock_file_ = std::move(other.lock_file_);
            other.lock_file_.clear();
        }
        return *this;
    }

    void release() noexcept {
        if (!lock_file_.empty()) {
            std::error_code ec;
            std::filesystem::remove(lock_file_, ec);
            lock_file_.clear();
        }
    }

    bool active() const { return !lock_file_.empty(); }
    const std::filesystem::path& path() const { return lock_file_; }

private:
    std::filesystem::path lock_file_;
};

/// Open, indexed AoniRepo v1 handle kept in memory for instant browsing, previews,
/// deduplicated backups, restore, prune, compaction, and integrity verification.
class AoniRepo {
public:
    static void init(const std::string& repo_path, const std::string& password, int zstd_level = 3);
    static std::unique_ptr<AoniRepo> open(const std::string& repo_path, const std::string& password);

    const std::string& path() const { return repo_path_; }
    int zstd_level() const { return zstd_level_; }
    bool is_append_only() const { return append_only_; }
    void set_append_only(bool enabled);

    /// Cooperative lock files in `<repo>/locks/` to coordinate multi-machine access.
    std::vector<RepoLockInfo> list_active_locks(int64_t stale_ttl_secs = 1800) const;
    RepoLockGuard acquire_lock(bool exclusive, int64_t stale_ttl_secs = 1800) const;

    /// Reload all index files from disk into memory.
    void reload_index();

    /// Run a multithreaded deduplicated, zstd-compressed, AES-256-GCM-encrypted backup.
    BackupReport backup(
        const std::vector<std::string>& sources,
        const std::vector<std::string>& excludes,
        const std::vector<std::string>& tags,
        const std::string& task_id,
        const std::string& task_name,
        bool follow_symlinks = false,
        const ProgressCallback& on_progress = nullptr,
        std::atomic<bool>* cancel_flag = nullptr,
        const std::string& destination_name = "",
        const VssSnapshotSet* vss = nullptr);

    std::vector<SnapshotSummary> list_snapshots(const std::string& filter_task_id = "") const;
    SnapshotFull load_snapshot(const std::string& snapshot_id) const;

    /// Stream bytes from a file inside a snapshot directly into memory (0 disk writes).
    /// Returns (bytes, total_file_size, duration_ms).
    std::tuple<std::vector<uint8_t>, uint64_t, double> read_file_bytes(
        const std::string& snapshot_id,
        const std::string& file_path,
        uint64_t offset,
        size_t max_bytes) const;

    /// Extract a single file into `%TEMP%\AoniBackup-Open\<uuid>\<name>` marked read-only.
    std::tuple<std::filesystem::path, uint64_t, double> extract_file_ephemeral(
        const std::string& snapshot_id,
        const std::string& file_path) const;

    RestoreReport restore(
        const std::string& snapshot_id,
        const std::string& subpath,
        const std::filesystem::path& destination) const;

    /// Compare two snapshots and return added, modified, and removed files.
    SnapshotDiffReport diff_snapshots(
        const std::string& base_snapshot_id,
        const std::string& target_snapshot_id) const;

    size_t delete_snapshots_and_prune(const std::vector<std::string>& snapshot_ids);
    /// Repack fragmented packs whose dead byte ratio is >= `min_dead_ratio` (zero re-encryption).
    CompactReport compact(double min_dead_ratio = 0.35);
    /// Verify snapshot metadata and optionally verify `sample_percent` (1..100) of unique chunks.
    CheckReport check(bool read_data, int sample_percent = 100) const;

    static uint64_t dir_size_bytes(const std::filesystem::path& dir);

private:
    std::string repo_path_;
    std::string repo_id_;
    int zstd_level_ = 3;
    bool append_only_ = false;
    Key256 key_{};
    std::unordered_map<std::string, ChunkLoc> index_;

    std::filesystem::path pack_file_path(const std::string& pack_id) const;
    std::vector<uint8_t> read_chunk_raw(const std::string& chunk_hash) const;
    std::vector<uint8_t> read_encrypted_file(const std::filesystem::path& p, const std::string& aad) const;
    void write_encrypted_file_atomic(
        const std::filesystem::path& p,
        const uint8_t* data,
        size_t len,
        const std::string& aad) const;
};

} // namespace aoni
