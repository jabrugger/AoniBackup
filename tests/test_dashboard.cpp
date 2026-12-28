#include "test_helpers.hpp"

#include "core/dashboard.hpp"
#include "core/models.hpp"

#include <string>
#include <unordered_set>
#include <vector>

TEST_CASE("dashboard metrics, freshness boundaries, sparkline ordering, and active override") {
    const int64_t now = 1'700'000'000;
    const int64_t kHour = 3600;

    auto make_task = [](const std::string& id,
                        const std::string& name,
                        bool enabled,
                        aoni::ScheduleKind sched,
                        std::vector<std::string> sources) {
        aoni::TaskConfig t;
        t.id = id;
        t.name = name;
        t.enabled = enabled;
        t.schedule.kind = sched;
        t.sources = std::move(sources);
        return t;
    };

    auto make_run = [](const std::string& task_id,
                       aoni::RunStatus st,
                       int64_t started_unix,
                       uint64_t total_bytes = 0,
                       uint64_t packed_bytes = 0) {
        aoni::TaskRunRecord r;
        r.task_id = task_id;
        r.status = st;
        r.started_unix = started_unix;
        if (total_bytes > 0 || packed_bytes > 0) {
            aoni::DestinationRunResult d;
            d.total_bytes = total_bytes;
            d.data_added_packed_bytes = packed_bytes;
            r.destination_results.push_back(d);
        }
        return r;
    };

    std::vector<aoni::TaskConfig> tasks = {
        make_task("t1", "Documentos", true, aoni::ScheduleKind::Daily, {"C:\\Docs"}),
        make_task("t2", "Fotos", true, aoni::ScheduleKind::Weekly, {"D:\\Fotos", "E:\\RAW"}),
        make_task("t3", "BaseDatos", true, aoni::ScheduleKind::Manual, {"C:\\DB"}),
        make_task("t4", "ArchivoViejo", false, aoni::ScheduleKind::Manual, {}),
        make_task("t5", "EnCurso", true, aoni::ScheduleKind::Interval, {"C:\\Work"}),
    };

    // Ordered newest first per task (as returned by Store::list_runs)
    std::vector<aoni::TaskRunRecord> runs = {
        // t1: fresh <= 24h boundary (exact 24h), Success, 1000 sel / 400 packed across 2 dests
        [&]() {
            auto r = make_run("t1", aoni::RunStatus::Success, now - 24 * kHour);
            aoni::DestinationRunResult d1; d1.total_bytes = 800; d1.data_added_packed_bytes = 150;
            aoni::DestinationRunResult d2; d2.total_bytes = 1000; d2.data_added_packed_bytes = 250;
            r.destination_results = {d1, d2};
            return r;
        }(),
        make_run("t1", aoni::RunStatus::Failed, now - 30 * kHour),

        // t2: Partial at exact 48h boundary -> counts as fresh_48h, not stale
        make_run("t2", aoni::RunStatus::Partial, now - 48 * kHour, 2000, 500),

        // t3: latest Failed, previous Success at 48h + 1s -> fresh_stale, has_issue
        make_run("t3", aoni::RunStatus::Failed, now - 2 * kHour),
        make_run("t3", aoni::RunStatus::Success, now - (48 * kHour + 1), 300, 100),

        // t5: has old Success, but currently active -> Running overrides latest status and last sparkline slot
        make_run("t5", aoni::RunStatus::Success, now - 5 * kHour, 50, 20),
    };

    std::unordered_set<std::string> active = {"t5"};
    auto state = aoni::compute_dashboard_state(tasks, runs, active, now, 4);

    // Card 1: tasks & storage
    CHECK(state.metrics.total_tasks == 5);
    CHECK(state.metrics.enabled_tasks == 4);
    CHECK(state.metrics.paused_tasks == 1);
    CHECK(state.metrics.selected_bytes == (1000 + 2000 + 300 + 50));
    CHECK(state.metrics.stored_bytes == (400 + 500 + 100 + 20));

    // Card 2: status counts
    CHECK(state.metrics.count_ok == 1);      // t1
    CHECK(state.metrics.count_partial == 1); // t2
    CHECK(state.metrics.count_failed == 1);  // t3
    CHECK(state.metrics.count_none == 1);    // t4
    CHECK(state.metrics.count_running == 1); // t5

    // Card 3: freshness boundaries
    CHECK(state.metrics.fresh_24h == 2);   // t1 (24h exact), t5 (5h)
    CHECK(state.metrics.fresh_48h == 1);   // t2 (48h exact)
    CHECK(state.metrics.fresh_stale == 1); // t3 (48h + 1s)
    CHECK(state.metrics.fresh_none == 1);  // t4 (never)

    // Sources summary formatting
    REQUIRE(state.rows.size() == 5);
    CHECK(state.rows[0].sources_summary == "C:\\Docs");
    CHECK(state.rows[1].sources_summary == "D:\\Fotos (+1)");
    CHECK(state.rows[3].sources_summary == "(sin orígenes)");

    // Sparkline ordering (oldest -> newest, 4 slots)
    CHECK(state.rows[0].history_slots == std::vector<aoni::RunSlotState>{
        aoni::RunSlotState::Empty,
        aoni::RunSlotState::Empty,
        aoni::RunSlotState::Failed,
        aoni::RunSlotState::Success,
    });
    CHECK(state.rows[0].errors_count == 1);
    CHECK(state.rows[4].is_running);
    CHECK(state.rows[4].history_slots.back() == aoni::RunSlotState::Running);

    // Filters & case-insensitive search
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::All, "") == std::vector<size_t>{0, 1, 2, 3, 4});
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::Issues, "") == std::vector<size_t>{1, 2});
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::Stale48h, "") == std::vector<size_t>{2, 3});
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::Scheduled, "") == std::vector<size_t>{0, 1, 4});
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::All, "d:\\fotos") == std::vector<size_t>{1});
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::All, "DATABASE").empty());
    CHECK(aoni::filter_task_rows(state.rows, aoni::TaskFilter::All, "basedatos") == std::vector<size_t>{2});
}

TEST_CASE("make_unique_imported_task_name avoids collisions deterministically") {
    std::unordered_set<std::string> used = {"Backup Diario"};
    CHECK(aoni::make_unique_imported_task_name("Nueva", used) == "Nueva");

    std::string n1 = aoni::make_unique_imported_task_name("Backup Diario", used);
    CHECK(n1 == "Backup Diario (importada)");
    used.insert(n1);

    std::string n2 = aoni::make_unique_imported_task_name("Backup Diario", used);
    CHECK(n2 == "Backup Diario (importada 2)");
    used.insert(n2);

    std::string n3 = aoni::make_unique_imported_task_name("Backup Diario", used);
    CHECK(n3 == "Backup Diario (importada 3)");
}
