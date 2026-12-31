#pragma once

#include "core/models.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace aoni {

/// A task whose stored configuration can no longer be read.
struct BrokenTask {
    std::string id;
    std::string name;
    bool enabled = true;
    std::string error;
};

/// SQLite3 WAL-backed persistence for repositories, tasks, run history, and logs.
class Store {
public:
    explicit Store(const std::filesystem::path& db_path);
    static Store open_in_memory();
    static std::filesystem::path user_db_path();
    static std::filesystem::path service_db_path();
    static std::filesystem::path default_db_path();
    static const wchar_t* service_data_dir_sddl();
    /// Creates or locks down the service data folder. Whatever a standard user could have planted
    /// there is moved aside, never used. Returns the new paths of what was moved. Requires admin.
    static std::vector<std::filesystem::path> ensure_service_data_dir_acls();
    static std::vector<std::filesystem::path> secure_data_dir(const std::filesystem::path& root);

    ~Store();
    Store(Store&& other) noexcept;
    Store& operator=(Store&& other) noexcept;
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    void upsert_repository(const RepositoryConfig& repo);
    std::vector<RepositoryConfig> list_repositories() const;
    std::optional<RepositoryConfig> get_repository(const std::string& id_or_name) const;
    bool delete_repository(const std::string& id);

    void upsert_task(const TaskConfig& task);
    /// One unreadable task does not hide the others: it is left out and reported in `broken`.
    std::vector<TaskConfig> list_tasks(std::vector<BrokenTask>* broken = nullptr) const;
    std::optional<TaskConfig> get_task(const std::string& id_or_name) const;
    bool delete_task(const std::string& id);

    void create_run(const TaskRunRecord& run);
    void update_run(const TaskRunRecord& run);
    /// Runs still "running" when the engine starts were cut short (power loss, crash). Returns how many.
    size_t fail_interrupted_runs(const std::string& reason);
    std::vector<TaskRunRecord> list_runs(const std::string& task_id = "", int limit = 50) const;

    void append_log(const std::string& run_id, const std::string& level, const std::string& message);
    std::vector<LogEntry> list_logs(const std::string& run_id) const;

    std::optional<std::string> get_setting(const std::string& key) const;
    void set_setting(const std::string& key, const std::string& value);

    ConfigExportBundle export_config() const;

    /// Makes this database an exact copy of `other`.
    void replace_with(const Store& other);
    /// Adds the runs, logs and settings of another database that this one lacks.
    void import_history(const std::filesystem::path& other_db, bool overwrite_settings);
    /// Runs `body` atomically: everything is undone if it throws.
    void transaction(const std::function<void()>& body);

private:
    sqlite3* db_ = nullptr;
    explicit Store(sqlite3* db);
    void migrate();
    void exec(const char* sql) const;
};

} // namespace aoni
