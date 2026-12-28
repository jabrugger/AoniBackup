#pragma once

#include "core/models.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace aoni {

enum class RunSlotState : uint8_t {
    Empty = 0,
    Success = 1,
    Partial = 2,
    Failed = 3,
    Running = 4,
};

enum class TaskFilter {
    All = 0,
    Issues = 1,
    Stale48h = 2,
    Scheduled = 3,
};

struct DashboardMetrics {
    // Card 1: Tasks & Storage
    int total_tasks = 0;
    int enabled_tasks = 0;
    int paused_tasks = 0;
    uint64_t selected_bytes = 0;
    uint64_t stored_bytes = 0;

    // Card 2: Execution status across tasks
    int count_none = 0;
    int count_ok = 0;
    int count_partial = 0;
    int count_running = 0;
    int count_failed = 0;

    // Card 3: Backup freshness
    int fresh_none = 0;
    int fresh_24h = 0;
    int fresh_48h = 0;
    int fresh_stale = 0;
};

struct TaskRowModel {
    size_t task_index = 0;
    std::string task_id;
    std::string name;
    std::string sources_summary;
    uint64_t selected_bytes = 0;
    uint64_t stored_bytes = 0;
    bool has_sizes = false;
    std::vector<RunSlotState> history_slots; // oldest -> newest
    RunStatus latest_status = RunStatus::Running;
    bool has_runs = false;
    bool is_running = false;
    bool enabled = true;
    bool is_manual = true;
    int errors_count = 0;
    int64_t last_ok_unix = 0;
    bool has_issue = false;
    bool is_stale_48h = true;
};

struct DashboardState {
    DashboardMetrics metrics;
    std::vector<TaskRowModel> rows;
};

DashboardState compute_dashboard_state(
    const std::vector<TaskConfig>& tasks,
    const std::vector<TaskRunRecord>& runs,
    const std::unordered_set<std::string>& active_task_ids,
    int64_t now_unix,
    size_t history_slot_count = 14);

std::vector<size_t> filter_task_rows(
    const std::vector<TaskRowModel>& rows,
    TaskFilter filter,
    const std::string& search_utf8);

std::string make_unique_imported_task_name(
    const std::string& base_name,
    const std::unordered_set<std::string>& used_names);

} // namespace aoni
