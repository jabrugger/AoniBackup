#pragma once

#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/repo.hpp"
#include "core/store.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aoni {

std::pair<RepositoryConfig, std::string> register_repository(
    Store& store,
    CredentialStore& creds,
    const std::string& name,
    const std::string& path,
    int zstd_level = 3,
    std::optional<uint64_t> min_free_bytes = std::nullopt,
    std::optional<std::string> existing_recovery_key = std::nullopt,
    const std::string& net_user = "",
    const std::string& net_password = "");

std::unique_ptr<AoniRepo> open_repo_for_config(
    const RepositoryConfig& cfg,
    CredentialStore& creds);

TaskRunRecord run_task(
    Store& store,
    CredentialStore& creds,
    const std::string& task_id_or_name,
    const ProgressCallback& on_progress = nullptr,
    std::atomic<bool>* cancel_flag = nullptr);

struct ScheduleProblem {
    std::string task;
    std::string message;
};

struct SchedulePass {
    std::vector<std::string> due; // task ids: their slot has come, or a failed run must be retried
    std::vector<ScheduleProblem> problems;
};

/// One round of the scheduler. A task that cannot be read is recorded as a failed run and does not
/// stop the others.
SchedulePass find_due_tasks(Store& store, int64_t now_unix);

inline constexpr const char* INTERRUPTED_BY_CRASH = "Interrumpida: el equipo o el programa se cerró durante el respaldo";
inline constexpr const char* INTERRUPTED_BY_STOP = "Interrumpida al detenerse el servicio";

} // namespace aoni
