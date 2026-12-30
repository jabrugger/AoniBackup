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
