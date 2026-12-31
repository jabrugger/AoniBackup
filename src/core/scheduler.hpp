#pragma once

#include "core/models.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace aoni {

bool schedule_is_due(
    const ScheduleConfig& schedule,
    std::optional<int64_t> last_run_unix,
    int64_t created_unix,
    int64_t now_unix);

std::optional<int64_t> schedule_next_run(
    const ScheduleConfig& schedule,
    std::optional<int64_t> last_run_unix,
    int64_t created_unix,
    int64_t now_unix);

/// A failed scheduled task is tried again after 5 min, 15 min, 1 h and 3 h instead of waiting for
/// its next slot. `newest_first` are its latest runs. Tasks that must not run late are not retried.
bool retry_is_due(const ScheduleConfig& schedule, const std::vector<TaskRunRecord>& newest_first, int64_t now_unix);
inline constexpr int RETRY_DELAYS_MINUTES[] = {5, 15, 60, 180};

} // namespace aoni
