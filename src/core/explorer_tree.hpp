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

} // namespace aoni
