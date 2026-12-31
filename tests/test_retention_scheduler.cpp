#include "test_helpers.hpp"

#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/retention.hpp"
#include "core/scheduler.hpp"

#include <algorithm>
#include <ctime>
#include <vector>

TEST_CASE("retention_policy") {
    int64_t now = 1796126400; // 2026-12-01
    auto mk = [](const char* id, const char* tree, const char* ym, int64_t ts, bool partial) {
        return aoni::RetentionCandidate{id, tree, ts, ym, partial, false};
    };

    std::vector<aoni::RetentionCandidate> snaps = {
        mk("m1", "tree-A", "2026-01", now - 310 * 86400, false),
        mk("m2", "tree-B", "2026-02", now - 280 * 86400, false),
        mk("m3", "tree-C", "2026-03", now - 250 * 86400, false),
        mk("m4", "tree-C", "2026-04", now - 220 * 86400, false),
        mk("m5", "tree-C", "2026-05", now - 190 * 86400, false),
        mk("partial_old", "tree-X", "2026-06", now - 160 * 86400, true),
        mk("recent", "tree-C", "2026-11", now - 3 * 86400, false),
    };

    aoni::RetentionPolicy pol{35, 3, true};

    // Partial run must delete NOTHING
    auto p_fail = aoni::plan_retention(snaps, pol, now, false);
    REQUIRE(p_fail.delete_ids.empty());

    // Clean run keeps m1, m2, m3 (3 distinct months) + recent; prunes m4, m5, partial_old
    auto p_ok = aoni::plan_retention(snaps, pol, now, true);
    REQUIRE(p_ok.monthly_distinct_ids.size() == 3);
    REQUIRE(p_ok.monthly_distinct_ids[0] == "m1");
    REQUIRE(p_ok.monthly_distinct_ids[1] == "m2");
    REQUIRE(p_ok.monthly_distinct_ids[2] == "m3");
    REQUIRE(p_ok.delete_ids.size() == 3);
}

TEST_CASE("scheduler_interval_and_manual") {
    aoni::ScheduleConfig s;
    s.kind = aoni::ScheduleKind::Interval;
    s.interval_minutes = 60;
    int64_t created = 1000000;
    REQUIRE(!aoni::schedule_is_due(s, created, created, created + 3599));
    REQUIRE(aoni::schedule_is_due(s, created, created, created + 3600));

    aoni::ScheduleConfig m;
    m.kind = aoni::ScheduleKind::Manual;
    REQUIRE(!aoni::schedule_is_due(m, std::nullopt, created, created + 9999999));
}

TEST_CASE("scheduler_catchup_run_if_missed") {
    std::time_t now_t = std::time(nullptr);
    std::tm loc{};
    localtime_s(&loc, &now_t);
    loc.tm_hour = 10; loc.tm_min = 0; loc.tm_sec = 0; loc.tm_isdst = -1;
    int64_t slot_10 = static_cast<int64_t>(std::mktime(&loc));

    aoni::ScheduleConfig sc;
    sc.kind = aoni::ScheduleKind::Daily;
    sc.hour = 10;
    sc.minute = 0;
    sc.run_if_missed = true;
    REQUIRE(aoni::schedule_is_due(sc, slot_10 - 86400, 0, slot_10 + 3 * 3600));
    sc.run_if_missed = false;
    REQUIRE(!aoni::schedule_is_due(sc, slot_10 - 86400, 0, slot_10 + 3 * 3600));
    REQUIRE(aoni::schedule_is_due(sc, slot_10 - 86400, 0, slot_10 + 120));
}

TEST_CASE("retention year boundary, parked snapshots, and partial exclusion") {
    // 2026-03-15T12:00:00Z
    int64_t now = 1773576000;
    auto mk = [](const char* id, const char* tree, const char* ym, int64_t ts, bool partial, bool parked) {
        return aoni::RetentionCandidate{id, tree, ts, ym, partial, parked};
    };

    std::vector<aoni::RetentionCandidate> snaps = {
        mk("2025-10", "t1", "2025-10", now - 165 * 86400, false, false),
        mk("2025-11", "t1", "2025-11", now - 135 * 86400, false, false), // duplicate content of 2025-10
        mk("2025-12", "t2", "2025-12", now - 105 * 86400, false, false), // year boundary distinct
        mk("2025-12-parked", "t0", "2025-12", now - 110 * 86400, false, true),
        mk("2026-01-partial", "t3", "2026-01", now - 74 * 86400, true, false), // must not enter monthly chain
        mk("2026-01", "t2", "2026-01", now - 73 * 86400, false, false), // duplicate content of 2025-12
        mk("2026-02", "t4", "2026-02", now - 40 * 86400, false, false), // new year distinct
        mk("2026-03-recent", "t4", "2026-03", now - 2 * 86400, false, false), // inside 35-day daily window
    };

    aoni::RetentionPolicy pol{35, 3, true};
    auto plan = aoni::plan_retention(snaps, pol, now, true);

    // Distinct monthly chain across year boundary: 2025-10 (t1), 2025-12 (t2), 2026-02 (t4)
    REQUIRE(plan.monthly_distinct_ids.size() == 3);
    CHECK(plan.monthly_distinct_ids[0] == "2025-10");
    CHECK(plan.monthly_distinct_ids[1] == "2025-12");
    CHECK(plan.monthly_distinct_ids[2] == "2026-02");

    auto kept = [&](const std::string& id) {
        return std::find(plan.keep_ids.begin(), plan.keep_ids.end(), id) != plan.keep_ids.end();
    };
    CHECK(kept("2025-12-parked"));
    CHECK(kept("2026-03-recent"));
    CHECK(!kept("2025-11"));
    CHECK(!kept("2026-01-partial"));
    CHECK(!kept("2026-01"));
}

TEST_CASE("a task that is always partial keeps one version per month and never its newest one") {
    const int64_t now = 1796126400; // 2026-12-01
    auto mk = [&](const char* id, const char* ym, int days_ago, bool partial) {
        return aoni::RetentionCandidate{id, std::string("tree-") + id, now - days_ago * 86400LL, ym, partial, false};
    };
    const std::vector<aoni::RetentionCandidate> snaps = {
        mk("clean-may", "2026-05", 200, false),
        mk("clean-jun", "2026-06", 170, false),
        mk("jul-a", "2026-07", 140, true),
        mk("jul-b", "2026-07", 130, true),
        mk("aug", "2026-08", 100, true),
        mk("sep", "2026-09", 70, true),
        mk("today", "2026-12", 0, true),
    };
    const auto plan = aoni::plan_retention(snaps, {35, 2, true}, now, true);
    CHECK(plan.monthly_distinct_ids == std::vector<std::string>{"clean-may", "clean-jun"}); // not displaced
    CHECK(plan.monthly_unverified_ids == std::vector<std::string>{"sep", "today"});
    CHECK(plan.delete_ids == std::vector<std::string>{"jul-a", "jul-b", "aug"});

    // Even the strictest policy leaves the newest one.
    const auto strict = aoni::plan_retention({mk("old", "2026-07", 140, true), mk("new", "2026-12", 0, true)}, {0, 0, true}, now + 10, true);
    CHECK(strict.keep_ids == std::vector<std::string>{"new"});
}

TEST_CASE("failed scheduled runs are retried with growing delays") {
    aoni::ScheduleConfig daily;
    daily.kind = aoni::ScheduleKind::Daily;
    const int64_t t0 = 1'800'000'000;
    auto run = [](aoni::RunStatus status, int64_t at) {
        aoni::TaskRunRecord r;
        r.status = status;
        r.started_unix = at;
        return r;
    };
    using S = aoni::RunStatus;
    std::vector<aoni::TaskRunRecord> runs = {run(S::Failed, t0), run(S::Success, t0 - 86400)};
    CHECK_FALSE(aoni::retry_is_due(daily, runs, t0 + 4 * 60));
    CHECK(aoni::retry_is_due(daily, runs, t0 + 5 * 60));

    runs.insert(runs.begin(), run(S::Failed, t0 + 300));
    CHECK_FALSE(aoni::retry_is_due(daily, runs, t0 + 300 + 14 * 60));
    CHECK(aoni::retry_is_due(daily, runs, t0 + 300 + 15 * 60));
    for (int i = 2; i < 5; ++i) runs.insert(runs.begin(), run(S::Failed, t0 + 300 * i));
    CHECK_FALSE(aoni::retry_is_due(daily, runs, t0 + 23 * 3600)); // gives up until the next slot
    runs.insert(runs.begin(), run(S::Failed, t0 + 86400));
    CHECK(aoni::retry_is_due(daily, runs, t0 + 86400 + 5 * 60)); // which has its own retries

    for (auto status : {S::Success, S::Partial, S::Cancelled, S::Running}) {
        CHECK_FALSE(aoni::retry_is_due(daily, {run(status, t0)}, t0 + 86400));
    }
    CHECK_FALSE(aoni::retry_is_due(daily, {}, t0));
    const std::vector<aoni::TaskRunRecord> one = {run(S::Failed, t0)};
    daily.run_if_missed = false;
    CHECK_FALSE(aoni::retry_is_due(daily, one, t0 + 3600));
    CHECK_FALSE(aoni::retry_is_due(aoni::ScheduleConfig{}, one, t0 + 3600)); // manual
}

TEST_CASE("pack data is verified one part per week, covering every part in turn") {
    const int64_t now = 1'800'000'000;
    auto first = aoni::plan_data_check(std::nullopt, now);
    CHECK(first.due);
    CHECK(first.part == 1);
    CHECK_FALSE(aoni::plan_data_check(first.record, now + 3600).due);

    std::string saved = first.record;
    int64_t t = now;
    for (int expected : {2, 3, 4, 1}) {
        t += aoni::DATA_CHECK_INTERVAL_SECS;
        const auto next = aoni::plan_data_check(saved, t);
        CHECK(next.due);
        CHECK(next.part == expected);
        saved = next.record;
    }
    CHECK(aoni::plan_data_check(saved, t - 10).due); // clock set back
    CHECK(aoni::plan_data_check(std::string("garbage"), now).part == 1);
}
