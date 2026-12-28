#include "core/dashboard.hpp"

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

RunSlotState slot_from_status(RunStatus status) {
    switch (status) {
        case RunStatus::Success: return RunSlotState::Success;
        case RunStatus::Partial: return RunSlotState::Partial;
        case RunStatus::Failed: return RunSlotState::Failed;
        case RunStatus::Running: return RunSlotState::Running;
        default: return RunSlotState::Empty;
    }
}

} // namespace

DashboardState compute_dashboard_state(
    const std::vector<TaskConfig>& tasks,
    const std::vector<TaskRunRecord>& runs,
    const std::unordered_set<std::string>& active_task_ids,
    int64_t now_unix,
    size_t history_slot_count) {
    DashboardState state;
    state.rows.reserve(tasks.size());

    constexpr int64_t k24h = 24 * 3600;
    constexpr int64_t k48h = 48 * 3600;

    for (size_t i = 0; i < tasks.size(); ++i) {
        const auto& t = tasks[i];
        ++state.metrics.total_tasks;
        if (t.enabled) ++state.metrics.enabled_tasks;
        else ++state.metrics.paused_tasks;

        TaskRowModel row;
        row.task_index = i;
        row.task_id = t.id;
        row.name = t.name;
        row.enabled = t.enabled;
        row.is_manual = (t.schedule.kind == ScheduleKind::Manual);

        if (t.sources.empty()) {
            row.sources_summary = "(sin orígenes)";
        } else if (t.sources.size() == 1) {
            row.sources_summary = t.sources[0];
        } else {
            row.sources_summary = t.sources[0] + " (+" + std::to_string(t.sources.size() - 1) + ")";
        }

        // Collect recent runs for this task (runs are ordered newest first)
        std::vector<const TaskRunRecord*> truns;
        for (const auto& r : runs) {
            if (r.task_id == t.id) truns.push_back(&r);
        }

        row.is_running = (active_task_ids.count(t.id) > 0);
        row.has_runs = !truns.empty();

        uint64_t latest_sel_bytes = 0;
        uint64_t latest_stored_bytes = 0;
        bool got_sizes = false;
        int64_t last_ok_u = 0;
        int err_cnt = 0;

        for (const auto* r : truns) {
            if (r->status == RunStatus::Failed) ++err_cnt;
            if ((r->status == RunStatus::Success || r->status == RunStatus::Partial) && last_ok_u == 0) {
                last_ok_u = r->started_unix;
            }
            if (!got_sizes && !r->destination_results.empty()) {
                for (const auto& d : r->destination_results) {
                    latest_sel_bytes = std::max(latest_sel_bytes, d.total_bytes);
                    latest_stored_bytes += d.data_added_packed_bytes;
                }
                got_sizes = true;
            }
        }

        row.errors_count = err_cnt;
        row.last_ok_unix = last_ok_u;
        row.has_sizes = got_sizes;
        row.selected_bytes = latest_sel_bytes;
        row.stored_bytes = latest_stored_bytes;
        state.metrics.selected_bytes += latest_sel_bytes;
        state.metrics.stored_bytes += latest_stored_bytes;

        // Build history sparkline slots (oldest -> newest)
        row.history_slots.assign(history_slot_count, RunSlotState::Empty);
        if (history_slot_count > 0) {
            size_t count_take = std::min(history_slot_count, truns.size());
            size_t start_slot = history_slot_count - count_take;
            for (size_t k = 0; k < count_take; ++k) {
                const auto* r = truns[count_take - 1 - k];
                row.history_slots[start_slot + k] = slot_from_status(r->status);
            }
            if (row.is_running) {
                row.history_slots.back() = RunSlotState::Running;
            }
        }

        // Card 2 status counters
        if (row.is_running) {
            row.latest_status = RunStatus::Running;
            ++state.metrics.count_running;
        } else if (!truns.empty()) {
            row.latest_status = truns.front()->status;
            if (row.latest_status == RunStatus::Success) {
                ++state.metrics.count_ok;
            } else if (row.latest_status == RunStatus::Partial) {
                row.has_issue = true;
                ++state.metrics.count_partial;
            } else if (row.latest_status == RunStatus::Failed) {
                row.has_issue = true;
                ++state.metrics.count_failed;
            } else {
                ++state.metrics.count_none;
            }
        } else {
            ++state.metrics.count_none;
        }

        // Card 3 freshness counters
        if (last_ok_u <= 0) {
            row.is_stale_48h = true;
            ++state.metrics.fresh_none;
        } else {
            int64_t age = now_unix - last_ok_u;
            if (age <= k24h) {
                row.is_stale_48h = false;
                ++state.metrics.fresh_24h;
            } else if (age <= k48h) {
                row.is_stale_48h = false;
                ++state.metrics.fresh_48h;
            } else {
                row.is_stale_48h = true;
                ++state.metrics.fresh_stale;
            }
        }

        state.rows.push_back(std::move(row));
    }

    return state;
}

std::vector<size_t> filter_task_rows(
    const std::vector<TaskRowModel>& rows,
    TaskFilter filter,
    const std::string& search_utf8) {
    const std::string q = to_lower_ascii(search_utf8);
    std::vector<size_t> visible;
    visible.reserve(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        if (filter == TaskFilter::Issues && !r.has_issue) continue;
        if (filter == TaskFilter::Stale48h && !r.is_stale_48h) continue;
        if (filter == TaskFilter::Scheduled && r.is_manual) continue;
        if (!q.empty()) {
            if (to_lower_ascii(r.name).find(q) == std::string::npos &&
                to_lower_ascii(r.sources_summary).find(q) == std::string::npos) {
                continue;
            }
        }
        visible.push_back(i);
    }
    return visible;
}

std::string make_unique_imported_task_name(
    const std::string& base_name,
    const std::unordered_set<std::string>& used_names) {
    if (used_names.count(base_name) == 0) {
        return base_name;
    }
    std::string candidate = base_name + " (importada)";
    int n = 2;
    while (used_names.count(candidate) > 0) {
        candidate = base_name + " (importada " + std::to_string(n++) + ")";
    }
    return candidate;
}

} // namespace aoni
