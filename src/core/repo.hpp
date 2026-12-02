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

/// Open, indexed AoniRepo v1 handle kept in memory for instant browsing, previews,
/// deduplicated backups, restore, prune, and integrity verification.
class AoniRepo {
public:
    static void init(const std::string& repo_path, const std::string& password, int zstd_level = 3);
    static std::unique_ptr<AoniRepo> open(const std::string& repo_path, const std::string& password);

    const std::string& path() const { return repo_path_; }
    int zstd_level() const { return zstd_level_; }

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

    size_t delete_snapshots_and_prune(const std::vector<std::string>& snapshot_ids);
    CheckReport check(bool read_data) const;

    static uint64_t dir_size_bytes(const std::filesystem::path& dir);

private:
    std::string repo_path_;
    std::string repo_id_;
    int zstd_level_ = 3;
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
