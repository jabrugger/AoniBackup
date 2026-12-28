#include "core/preflight.hpp"
#include "core/crypto.hpp"
#include "core/models.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace aoni {

namespace fs = std::filesystem;

PreflightReport check_destination(
    const std::string& path_str,
    std::optional<uint64_t> min_free_bytes,
    bool require_initialized) {
    fs::path p(utf8_to_wide(path_str));
    std::error_code ec;

    if (!fs::exists(p, ec)) {
        if (require_initialized) {
            throw std::runtime_error(
                "Destination '" + path_str + "' is not accessible or does not exist (drive unmounted or network unreachable?)");
        }
        if (!fs::create_directories(p, ec) && ec) {
            throw std::runtime_error("Destination '" + path_str + "' could not be created: " + ec.message());
        }
    }

    bool repo_init = fs::is_regular_file(p / L"config", ec);
    if (require_initialized && !repo_init) {
        if (fs::is_regular_file(p / L"config.json", ec)) {
            throw std::runtime_error(
                "Destination '" + path_str + "' uses the previous experimental format (config.json). "
                "Create a new destination folder to use the current storage engine.");
        }
        throw std::runtime_error(
            "Destination '" + path_str + "' does not contain an initialized repository (missing config). Refusing to auto-initialize.");
    }

    // Write probe
    fs::path probe = p / utf8_to_wide(".aoni-probe-" + generate_uuid_v4().substr(0, 8));
    {
        std::ofstream os(probe, std::ios::binary | std::ios::trunc);
        if (!os) {
            throw std::runtime_error("Destination '" + path_str + "' is not writable");
        }
        os << "ok";
    }
    fs::remove(probe, ec);

    PreflightReport rep;
    rep.path = path_str;
    rep.reachable = true;
    rep.writable = true;
    rep.repo_initialized = repo_init;

    ULARGE_INTEGER avail{}, total{}, total_free{};
    if (GetDiskFreeSpaceExW(p.c_str(), &avail, &total, &total_free)) {
        rep.free_bytes = avail.QuadPart;
        rep.total_bytes = total.QuadPart;
    }

    if (min_free_bytes && rep.free_bytes && *rep.free_bytes < *min_free_bytes) {
        throw std::runtime_error(
            "Insufficient free space on '" + path_str + "': available " +
            std::to_string(*rep.free_bytes) + " < required " + std::to_string(*min_free_bytes));
    }

    return rep;
}

} // namespace aoni
