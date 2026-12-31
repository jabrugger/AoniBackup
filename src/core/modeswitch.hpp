#pragma once

#include "core/crypto.hpp"
#include "core/store.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace aoni {

enum class CarryOver {
    Nothing, // there was no configuration to bring
    Copied,  // the destination is now identical to the source
    Merged,  // both sides had changes of their own: joined without deleting anything
};

struct CarryOverReport {
    CarryOver result = CarryOver::Nothing;
    std::vector<std::string> missing_keys; // destinations whose recovery key was not found
};

/// Brings the configuration, history and keys of the mode being left into the one being entered.
/// The source is never emptied. Each hand-over is recorded on both sides, so an untouched
/// previous copy is replaced, while a database that changed on its own is merged.
CarryOverReport carry_over_config(
    const std::filesystem::path& from_db, CredentialStore& from_creds,
    const std::filesystem::path& to_db, CredentialStore& to_creds);

/// Notice for the user about the last mode change, shown by the GUI until acknowledged.
inline constexpr const char* MODE_NOTICE_SETTING = "mode_notice";
void add_mode_notice(Store& store, const std::string& text);
std::string describe_carry_over(const CarryOverReport& report);

} // namespace aoni
