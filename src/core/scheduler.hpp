#pragma once

#include "core/models.hpp"

#include <cstdint>
#include <optional>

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

} // namespace aoni
