#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

class IVssBackupComponents;

namespace aoni {

/// Returns true if the current process is running with elevated (Administrator) privileges.
bool is_process_elevated();

/// Extracts the normalized local fixed volume root (e.g. L"C:\\") for a source path.
/// Returns an empty string for UNC paths (\\server\share), relative paths, or non-fixed drives.
std::wstring extract_local_fixed_volume_root(const std::string& utf8_path);

/// RAII wrapper around a Windows Volume Shadow Copy Service (VSS) snapshot set.
/// Automatically cleans up and deletes all created shadow copies on destruction,
/// even when an exception or cancellation occurs.
class VssSnapshotSet {
public:
    VssSnapshotSet() = default;
    ~VssSnapshotSet();

    VssSnapshotSet(const VssSnapshotSet&) = delete;
    VssSnapshotSet& operator=(const VssSnapshotSet&) = delete;
    VssSnapshotSet(VssSnapshotSet&& other) noexcept;
    VssSnapshotSet& operator=(VssSnapshotSet&& other) noexcept;

    /// Attempts to create VSS shadow copies for all unique local fixed volumes
    /// referenced by `sources`. Non-local (UNC/SMB) sources are skipped silently.
    /// Returns true if at least one shadow volume was created; returns false and
    /// populates `warnings` if VSS is unavailable (e.g. not elevated) or no local
    /// fixed volumes needed snapshotting.
    bool create_for_sources(
        const std::vector<std::string>& sources,
        std::vector<std::string>& warnings);

    /// True if at least one volume mapping is active.
    bool active() const { return !mappings_.empty(); }

    /// Number of snapshotted volumes.
    size_t volume_count() const { return mappings_.size(); }

    /// Translates an original path (e.g. `C:\Users\...\file.dat`) to its shadow copy path
    /// (`\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN\Users\...\file.dat`).
    /// Unmapped volumes and UNC paths are returned unchanged.
    std::filesystem::path translate_path(const std::filesystem::path& original) const;

    /// Translates a shadow copy path back to its original logical path (`C:\Users\...\file.dat`)
    /// so snapshot entries, tree_id, incremental matching, and restore remain 100% identical.
    std::filesystem::path untranslate_path(const std::filesystem::path& shadow_path) const;

    /// Explicitly release and delete the shadow copies before destructor.
    void release() noexcept;

    /// For unit tests: inject a synthetic volume -> shadow prefix mapping without invoking COM/VSS.
    void add_mapping_for_test(const std::wstring& volume_root, const std::wstring& shadow_root);

private:
    struct VolumeMapping {
        std::wstring volume_root;       // e.g. L"C:\\"
        std::wstring volume_root_upper; // e.g. L"C:\\"
        std::wstring shadow_root;       // e.g. L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy1\\"
        std::wstring shadow_root_upper; // uppercase for case-insensitive matching
    };

    IVssBackupComponents* vss_ = nullptr;
    bool has_snapshot_set_ = false;
    bool com_initialized_ = false;
    // Stored as raw bytes (16 bytes = GUID) to keep <vss.h> out of this public header.
    unsigned char snapshot_set_id_[16]{};
    std::vector<VolumeMapping> mappings_;
};

} // namespace aoni
