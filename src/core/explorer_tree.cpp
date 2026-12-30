#include "core/explorer_tree.hpp"

#include <algorithm>
#include <cctype>

namespace aoni {
namespace {

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

std::string explorer_entry_basename(const std::string& path) {
    size_t end = path.size();
    while (end > 0 && (path[end - 1] == '/' || path[end - 1] == '\\')) --end;
    if (end == 0) return {};
    size_t pos = path.find_last_of("/\\", end - 1);
    if (pos == std::string::npos) return path.substr(0, end);
    return path.substr(pos + 1, end - pos - 1);
}

std::string explorer_entry_display_name(const FileEntry& entry, bool is_root_level) {
    std::string base = explorer_entry_basename(entry.path);
    if (is_root_level && entry.is_dir && base.size() == 1 &&
        std::isalpha(static_cast<unsigned char>(base[0]))) {
        base.push_back(':');
    }
    return base;
}

void sort_explorer_entries(std::vector<FileEntry>& entries) {
    std::sort(entries.begin(), entries.end(), [](const FileEntry& a, const FileEntry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir;
        std::string ba = to_lower_ascii(explorer_entry_basename(a.path));
        std::string bb = to_lower_ascii(explorer_entry_basename(b.path));
        if (ba != bb) return ba < bb;
        return to_lower_ascii(a.path) < to_lower_ascii(b.path);
    });
}

std::vector<size_t> filter_explorer_entries(
    const std::vector<FileEntry>& entries,
    const std::string& query_utf8) {
    std::vector<size_t> out;
    out.reserve(entries.size());
    std::string q = to_lower_ascii(query_utf8);
    if (q.empty()) {
        for (size_t i = 0; i < entries.size(); ++i) out.push_back(i);
        return out;
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        if (to_lower_ascii(entries[i].path).find(q) != std::string::npos) {
            out.push_back(i);
        }
    }
    return out;
}

} // namespace aoni
