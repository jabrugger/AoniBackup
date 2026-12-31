#include "core/retention.hpp"

#include <algorithm>
#include <map>
#include <sstream>
#include <unordered_set>

namespace aoni {

RetentionPlan plan_retention(
    const std::vector<RetentionCandidate>& candidates,
    const RetentionPolicy& policy,
    int64_t now_unix,
    bool current_run_clean,
    const SnapshotsContentEqualFn& content_equal) {
    RetentionPlan plan;
    if (!current_run_clean) {
        for (const auto& c : candidates) plan.keep_ids.push_back(c.id);
        plan.skipped_reason = "Current run was partial or failed; skipping snapshot rotation.";
        return plan;
    }

    std::unordered_set<std::string> keep;

    // 1. Parked snapshots are always kept
    for (const auto& c : candidates) {
        if (c.is_parked) keep.insert(c.id);
    }

    // 2. Daily minimum window
    int64_t cutoff = now_unix - static_cast<int64_t>(policy.daily_min_days) * 86400LL;
    const RetentionCandidate* newest_verified = nullptr;
    for (const auto& c : candidates) {
        if (c.time_unix >= cutoff) {
            keep.insert(c.id);
            plan.daily_window_ids.push_back(c.id);
        }
        if (!c.is_partial) {
            if (!newest_verified || c.time_unix > newest_verified->time_unix) {
                newest_verified = &c;
            }
        }
    }
    if (newest_verified) keep.insert(newest_verified->id);
    const auto newest = std::max_element(candidates.begin(), candidates.end(),
        [](const RetentionCandidate& a, const RetentionCandidate& b) { return a.time_unix < b.time_unix; });
    if (newest != candidates.end()) keep.insert(newest->id);

    // 3. Distinct monthly versions (verified snapshots only)
    auto monthly_chain = [&](const std::function<bool(const RetentionCandidate&)>& eligible) {
        std::vector<std::string> ids;
        if (policy.monthly_distinct_keep == 0) return ids;
        std::map<std::string, const RetentionCandidate*> latest_per_month;
        for (const auto& c : candidates) {
            if (!eligible(c)) continue;
            auto it = latest_per_month.find(c.year_month);
            if (it == latest_per_month.end() || c.time_unix > it->second->time_unix) {
                latest_per_month[c.year_month] = &c;
            }
        }

        std::vector<const RetentionCandidate*> distinct_chain;
        for (const auto& [ym, snap] : latest_per_month) {
            bool is_distinct = distinct_chain.empty();
            if (!is_distinct) {
                const auto* prev = distinct_chain.back();
                if (prev->tree_id == snap->tree_id) {
                    is_distinct = false;
                } else if (content_equal) {
                    is_distinct = !content_equal(*prev, *snap);
                } else {
                    is_distinct = true;
                }
            }
            if (is_distinct) {
                distinct_chain.push_back(snap);
            }
        }

        size_t keep_n = policy.monthly_distinct_keep;
        size_t start = distinct_chain.size() > keep_n ? (distinct_chain.size() - keep_n) : 0;
        for (size_t i = start; i < distinct_chain.size(); ++i) {
            keep.insert(distinct_chain[i]->id);
            ids.push_back(distinct_chain[i]->id);
        }
        return ids;
    };
    plan.monthly_distinct_ids = monthly_chain([](const RetentionCandidate& c) { return !c.is_partial; });

    // 4. A task that always has some unreadable file never produces a verified snapshot. Its months
    // since the last verified one are kept too, without taking the place of any verified version.
    plan.monthly_unverified_ids = monthly_chain([&](const RetentionCandidate& c) {
        return c.is_partial && (!newest_verified || c.time_unix > newest_verified->time_unix);
    });

    for (const auto& c : candidates) {
        if (keep.count(c.id)) plan.keep_ids.push_back(c.id);
        else plan.delete_ids.push_back(c.id);
    }
    return plan;
}

DataCheckPlan plan_data_check(const std::optional<std::string>& stored, int64_t now_unix) {
    long long last = 0;
    int last_part = 0;
    bool known = false;
    if (stored) {
        std::istringstream in(*stored);
        known = static_cast<bool>(in >> last >> last_part) && last_part >= 1 && last_part <= DATA_CHECK_PARTS;
    }
    DataCheckPlan plan;
    // A clock set back must not postpone the check indefinitely.
    plan.due = !known || now_unix < last || now_unix - last >= DATA_CHECK_INTERVAL_SECS;
    plan.part = known ? last_part % DATA_CHECK_PARTS + 1 : 1;
    plan.record = std::to_string(now_unix) + " " + std::to_string(plan.part);
    return plan;
}

} // namespace aoni
