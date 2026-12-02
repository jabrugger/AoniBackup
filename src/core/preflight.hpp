#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace aoni {

struct PreflightReport {
    std::string path;
    bool reachable = false;
    bool writable = false;
    bool repo_initialized = false;
    std::optional<uint64_t> free_bytes;
    std::optional<uint64_t> total_bytes;
};

PreflightReport check_destination(
    const std::string& path_str,
    std::optional<uint64_t> min_free_bytes,
    bool require_initialized);

} // namespace aoni
