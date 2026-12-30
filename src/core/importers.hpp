#pragma once

#include "core/models.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace aoni {

/// One backup task parsed from an external backup tool (or AoniBackup JSON export).
struct ImportedTask {
    TaskConfig task;
    std::string original_task_id;
    /// Original destination paths/descriptions from the source tool so the user can map them
    /// to existing or newly created encrypted AoniBackup repositories.
    std::vector<std::string> original_destinations;
    /// Non-fatal conversion notes (e.g. skipped FTP/Cloud target, unsupported event, plugin item).
    std::vector<std::string> warnings;
};

/// Result returned by an ImportProvider / ImporterRegistry call.
struct ImportResult {
    std::string provider_id;
    std::string provider_name;
    std::vector<ImportedTask> tasks;
    std::vector<std::string> warnings;
};

/// Candidate default folder where an external backup tool stores its task/profile files.
struct DefaultImportLocation {
    std::string label;
    std::filesystem::path directory;
};

/// Existing default folder discovered on the current machine for an ImportProvider.
struct DiscoveredImportSource {
    std::string provider_id;
    std::string provider_name;
    std::string label;
    std::filesystem::path directory;
    std::vector<std::filesystem::path> files;
};

/// Pluggable interface for importing backup jobs from external backup tools.
/// To add support for another backuper in the future, subclass ImportProvider and
/// register it in ImporterRegistry::default_registry().
class ImportProvider {
public:
    virtual ~ImportProvider() = default;

    virtual std::string id() const = 0;
    virtual std::string display_name() const = 0;
    /// Lowercase extensions without leading dot (e.g. {"lst"} or {"bkp", "kls", "xml"}).
    virtual std::vector<std::string> file_extensions() const = 0;

    /// Known default directories on Windows where this tool usually keeps its task/profile files.
    virtual std::vector<DefaultImportLocation> default_locations() const { return {}; }

    /// Returns a confidence score [0..100] indicating how likely `utf8_content` matches this provider.
    /// 0 means "cannot parse".
    virtual int detect_confidence(const std::string& utf8_content, const std::string& ext_lower) const = 0;

    /// Parse `utf8_content` into one or more ImportedTask records.
    /// Throws std::runtime_error if content is malformed or unsupported.
    virtual ImportResult parse(const std::string& utf8_content, const std::string& source_filename) const = 0;
};

/// Registry of all available backup importers with automatic format detection.
class ImporterRegistry {
public:
    /// Default registry pre-populated with AoniBackup JSON, Cobian Reflector / Backup 11,
    /// and KLS Backup importers.
    static const ImporterRegistry& default_registry();

    void register_provider(std::unique_ptr<ImportProvider> provider);
    const std::vector<std::unique_ptr<ImportProvider>>& providers() const { return providers_; }

    /// Read a file (auto-detecting UTF-8 / UTF-16 LE / UTF-16 BE / ANSI encoding) and import it.
    ImportResult import_file(
        const std::filesystem::path& file_path,
        const std::string& forced_provider_id = "") const;

    /// Detect format (unless `forced_provider_id` is given) and parse UTF-8 content directly.
    ImportResult import_text(
        const std::string& utf8_content,
        const std::string& filename_hint,
        const std::string& forced_provider_id = "") const;

    /// Discover existing default folders (and matching task files) for registered providers.
    /// If `provider_id` is non-empty, only that provider is checked.
    std::vector<DiscoveredImportSource> discover_default_sources(
        const std::string& provider_id = "") const;

    /// Returns the best existing default directory (preferring one that actually contains task files).
    std::optional<std::filesystem::path> best_default_directory(
        const std::string& provider_id = "") const;

private:
    std::vector<std::unique_ptr<ImportProvider>> providers_;
};

/// Reads a text file into UTF-8, handling UTF-8 BOM, UTF-16 LE BOM (Cobian Backup 11 Gravity),
/// UTF-16 BE BOM, plain UTF-8, and Windows ANSI (CP_ACP) fallback.
std::string read_text_file_auto_utf8(const std::filesystem::path& file_path);

} // namespace aoni
