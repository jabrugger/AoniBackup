#include "core/scheduler.hpp"

#include <algorithm>
#include <ctime>
#include <iterator>

namespace aoni {

namespace {
int tm_iso_weekday(const std::tm& t) {
    return t.tm_wday == 0 ? 7 : t.tm_wday; // 1=Mon..7=Sun
}

bool day_allowed(const ScheduleConfig& s, const std::tm& t) {
    if (s.kind != ScheduleKind::Weekly) return true;
    int iso = tm_iso_weekday(t);
    return std::find(s.days.begin(), s.days.end(), iso) != s.days.end();
}

std::optional<int64_t> make_local_slot(int64_t base_unix, int day_delta, int hour, int minute, std::tm& out_tm) {
    auto t = static_cast<std::time_t>(base_unix + static_cast<int64_t>(day_delta) * 86400LL);
    std::tm loc{};
    if (localtime_s(&loc, &t) != 0) return std::nullopt;
    loc.tm_hour = std::clamp(hour, 0, 23);
    loc.tm_min = std::clamp(minute, 0, 59);
    loc.tm_sec = 0;
    loc.tm_isdst = -1;
    std::time_t res = std::mktime(&loc);
    if (res == static_cast<std::time_t>(-1)) return std::nullopt;
    out_tm = loc;
    return static_cast<int64_t>(res);
}

std::optional<int64_t> last_slot_at_or_before(const ScheduleConfig& s, int64_t now_unix) {
    for (int back = 0; back <= 7; ++back) {
        std::tm loc{};
        auto slot = make_local_slot(now_unix, -back, s.hour, s.minute, loc);
        if (!slot || !day_allowed(s, loc)) continue;
        if (*slot <= now_unix) return slot;
    }
    return std::nullopt;
}

std::optional<int64_t> next_slot_after(const ScheduleConfig& s, int64_t now_unix) {
    for (int fwd = 0; fwd <= 8; ++fwd) {
        std::tm loc{};
        auto slot = make_local_slot(now_unix, fwd, s.hour, s.minute, loc);
        if (!slot || !day_allowed(s, loc)) continue;
        if (*slot > now_unix) return slot;
    }
    return std::nullopt;
}

int64_t ref_time(std::optional<int64_t> last_run_unix, int64_t created_unix) {
    return (last_run_unix && *last_run_unix > created_unix) ? *last_run_unix : created_unix;
}
} // namespace

bool schedule_is_due(
    const ScheduleConfig& schedule,
    std::optional<int64_t> last_run_unix,
    int64_t created_unix,
    int64_t now_unix) {
    int64_t ref = ref_time(last_run_unix, created_unix);
    switch (schedule.kind) {
        case ScheduleKind::Manual:
            return false;
        case ScheduleKind::Interval:
            if (schedule.interval_minutes <= 0) return false;
            return now_unix >= ref + static_cast<int64_t>(schedule.interval_minutes) * 60LL;
        case ScheduleKind::Daily:
        case ScheduleKind::Weekly: {
            auto slot = last_slot_at_or_before(schedule, now_unix);
            if (!slot || *slot <= ref) return false;
            if (!schedule.run_if_missed && (now_unix - *slot) > 300) return false;
            return true;
        }
    }
    return false;
}

bool retry_is_due(const ScheduleConfig& schedule, const std::vector<TaskRunRecord>& newest_first, int64_t now_unix) {
    if (schedule.kind == ScheduleKind::Manual || !schedule.run_if_missed || newest_first.empty()) return false;
    const int64_t last = newest_first.front().started_unix;
    size_t failures = 0;
    for (const auto& run : newest_first) {
        // Only this series of attempts: yesterday's failures must not use up today's retries.
        if (run.status != RunStatus::Failed || run.started_unix < last - 12 * 3600) break;
        ++failures;
    }
    if (failures == 0 || failures > std::size(RETRY_DELAYS_MINUTES)) return false;
    return now_unix >= last + RETRY_DELAYS_MINUTES[failures - 1] * 60LL;
}

std::optional<int64_t> schedule_next_run(
    const ScheduleConfig& schedule,
    std::optional<int64_t> last_run_unix,
    int64_t created_unix,
    int64_t now_unix) {
    if (schedule_is_due(schedule, last_run_unix, created_unix, now_unix)) {
        return now_unix;
    }
    switch (schedule.kind) {
        case ScheduleKind::Manual:
            return std::nullopt;
        case ScheduleKind::Interval:
            return ref_time(last_run_unix, created_unix) + static_cast<int64_t>(schedule.interval_minutes) * 60LL;
        case ScheduleKind::Daily:
        case ScheduleKind::Weekly:
            return next_slot_after(schedule, now_unix);
    }
    return std::nullopt;
}

} // namespace aoni
