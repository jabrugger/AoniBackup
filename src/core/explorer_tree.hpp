#pragma once

#include "core/models.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace aoni {

/// Returns the final segment after the last '/' (ignoring trailing '/').
std::string explorer_entry_basename(const std::string& path);

/// Display label for a TreeView node (formats single-letter root drives like "C" as "C:").
std::string explorer_entry_display_name(const FileEntry& entry, bool is_root_level);

/// Sorts entries directories-first, then ASCII case-insensitive by basename (tie-break full path).
void sort_explorer_entries(std::vector<FileEntry>& entries);

/// Returns indices of entries whose path contains `query_utf8` (ASCII case-insensitive).
std::vector<size_t> filter_explorer_entries(
    const std::vector<FileEntry>& entries,
    const std::string& query_utf8);

struct ExplorerSplitLayout {
    int snap_w = 0;
    int mid_w = 0;
    int prev_w = 0;
    int split_w = 8;
};

/// Computes clamped widths for the 3 Explorer panes (Snapshots | Tree/Search | Preview).
/// Passing 0 for snap_w_pref or prev_w_pref uses the responsive default.
ExplorerSplitLayout compute_explorer_split_layout(
    int total_w,
    int snap_w_pref,
    int prev_w_pref,
    int split_w = 8);

/// Formats a restic-style entry path (e.g. "C/dir/file.txt") as a Windows path ("C:\dir\file.txt").
std::string explorer_entry_windows_path(const std::string& path);

} // namespace aoni
