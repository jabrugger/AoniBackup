#pragma once

#include "core/models.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace aoni {

struct RetentionCandidate {
    std::string id;
    std::string tree_id;
    int64_t time_unix = 0;
    std::string year_month; // YYYY-MM
    bool is_partial = false;
    bool is_parked = false;
};

struct RetentionPlan {
    std::vector<std::string> keep_ids;
    std::vector<std::string> delete_ids;
    std::vector<std::string> monthly_distinct_ids;
    std::vector<std::string> monthly_unverified_ids; // months since the last verified snapshot
    std::vector<std::string> daily_window_ids;
    std::optional<std::string> skipped_reason;
};

using SnapshotsContentEqualFn =
    std::function<bool(const RetentionCandidate& prev, const RetentionCandidate& curr)>;

RetentionPlan plan_retention(
    const std::vector<RetentionCandidate>& candidates,
    const RetentionPolicy& policy,
    int64_t now_unix,
    bool current_run_clean,
    const SnapshotsContentEqualFn& content_equal = nullptr);

/// Reading pack data back is expensive (on cloud destinations it downloads it), so it is done
/// one part per week. `stored` is the value saved after the last successful data check.
inline constexpr int DATA_CHECK_PARTS = 4;
inline constexpr int64_t DATA_CHECK_INTERVAL_SECS = 7 * 24 * 3600;

struct DataCheckPlan {
    bool due = false;
    int part = 1;       // 1..DATA_CHECK_PARTS
    std::string record; // value to store once that part verifies
};

DataCheckPlan plan_data_check(const std::optional<std::string>& stored, int64_t now_unix);

} // namespace aoni
