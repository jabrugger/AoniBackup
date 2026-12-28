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

} // namespace aoni
